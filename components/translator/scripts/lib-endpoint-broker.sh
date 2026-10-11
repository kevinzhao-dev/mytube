#!/usr/bin/env bash

endpoint_broker_candidate_ports() {
    local preferred_port="$1"
    local port

    case "${preferred_port}" in
        ''|*[!0-9]*) return 1 ;;
    esac
    if [ "${preferred_port}" -lt 1 ] || [ "${preferred_port}" -gt 65535 ]; then
        return 1
    fi

    printf '%s\n' "${preferred_port}"
    for port in 18080 18081 18082 18083 18084 18085 18086 18087 18088 18089; do
        if [ "${port}" != "${preferred_port}" ]; then
            printf '%s\n' "${port}"
        fi
    done
}

# Return codes: 0=compatible, 10=incompatible HTTP service, 11=transport unavailable.
endpoint_broker_probe() {
    local host="$1"
    local port="$2"
    local model="$3"
    local models
    local curl_deadline_args=(
        --connect-timeout "${HEALTH_CONNECT_TIMEOUT_SECONDS}"
        --max-time "${HEALTH_MAX_TIME_SECONDS}"
    )

    if ! "${CURL}" -fsS "${curl_deadline_args[@]}" \
        "http://${host}:${port}/health" >/dev/null 2>&1; then
        return 11
    fi
    if ! models="$("${CURL}" -fsS "${curl_deadline_args[@]}" \
        --max-filesize 65536 "http://${host}:${port}/v1/models" 2>/dev/null)"; then
        return 10
    fi

    case "${models}" in
        *"\"id\":\"${model}\""*|*"\"id\": \"${model}\""*) return 0 ;;
    esac
    return 10
}

endpoint_broker_emit_endpoint() {
    local action="$1"
    local model="$2"
    local endpoint_base_url="$3"
    printf '{"type":"endpoint","action":"%s","model":"%s","baseUrl":"%s"}\n' \
        "$(json_escape "${action}")" \
        "$(json_escape "${model}")" \
        "$(json_escape "${endpoint_base_url}")"
}

endpoint_broker_emit_rejection() {
    local port="$1"
    local category="$2"
    printf '{"type":"candidate-rejected","port":%s,"category":"%s"}\n' \
        "${port}" "$(json_escape "${category}")"
}

endpoint_broker_emit_error() {
    local category="$1"
    local message="$2"
    printf '{"type":"error","category":"%s","message":"%s"}\n' \
        "$(json_escape "${category}")" "$(json_escape "${message}")"
}

# TRANSLATOR_ENDPOINTS is an ordered, comma-separated route list. The entry
# "local" selects the managed llama.cpp broker above; "NAME|BASE_URL[|MODEL]"
# selects an OpenAI-compatible endpoint, defaulting MODEL to TRANSLATOR_MODEL.
ENDPOINT_ROUTE_NAMES=()
ENDPOINT_ROUTE_URLS=()
ENDPOINT_ROUTE_MODELS=()
ENDPOINT_ROUTES_ERROR=""

endpoint_broker_load_routes() {
    local routes="$1"
    local default_model="$2"
    local entry name rest url model

    ENDPOINT_ROUTE_NAMES=()
    ENDPOINT_ROUTE_URLS=()
    ENDPOINT_ROUTE_MODELS=()
    ENDPOINT_ROUTES_ERROR=""
    while IFS= read -r -d ',' entry; do
        if [ "${entry}" = "local" ]; then
            ENDPOINT_ROUTE_NAMES+=("local")
            ENDPOINT_ROUTE_URLS+=("")
            ENDPOINT_ROUTE_MODELS+=("${default_model}")
            continue
        fi
        case "${entry}" in
            *'|'*) ;;
            *)
                ENDPOINT_ROUTES_ERROR="route '${entry}' must be 'local' or NAME|BASE_URL[|MODEL]"
                return 1
                ;;
        esac
        name="${entry%%|*}"
        rest="${entry#*|}"
        url="${rest%%|*}"
        model="${default_model}"
        if [ "${rest}" != "${url}" ]; then
            model="${rest#*|}"
        fi
        case "${name}" in
            ''|local|*[!A-Za-z0-9._-]*)
                ENDPOINT_ROUTES_ERROR="route name '${name}' must use letters, digits, '.', '_', or '-' and must not be 'local'"
                return 1
                ;;
        esac
        case "${url}" in
            http://?*|https://?*) ;;
            *)
                ENDPOINT_ROUTES_ERROR="route ${name} base URL must be an absolute http(s) URL"
                return 1
                ;;
        esac
        case "${url}" in
            *[[:space:]?#@]*)
                ENDPOINT_ROUTES_ERROR="route ${name} base URL must not contain whitespace, credentials, a query, or a fragment"
                return 1
                ;;
        esac
        case "${model}" in
            ''|*[[:space:]\|]*)
                ENDPOINT_ROUTES_ERROR="route ${name} model must be a nonempty name without whitespace or '|'"
                return 1
                ;;
        esac
        ENDPOINT_ROUTE_NAMES+=("${name}")
        ENDPOINT_ROUTE_URLS+=("${url%/}")
        ENDPOINT_ROUTE_MODELS+=("${model}")
    done < <(printf '%s,' "${routes}")

    if [ "${#ENDPOINT_ROUTE_NAMES[@]}" -eq 0 ]; then
        ENDPOINT_ROUTES_ERROR="at least one route is required"
        return 1
    fi
}

endpoint_broker_routes_include_local() {
    local name
    for name in "${ENDPOINT_ROUTE_NAMES[@]}"; do
        if [ "${name}" = "local" ]; then
            return 0
        fi
    done
    return 1
}

# Return codes: 0=compatible, 10=incompatible HTTP service, 11=transport unavailable.
endpoint_broker_probe_remote() {
    local base_url="$1"
    local model="$2"
    local models
    local status

    if models="$("${CURL}" -fsS \
        --connect-timeout "${HEALTH_CONNECT_TIMEOUT_SECONDS}" \
        --max-time "${HEALTH_MAX_TIME_SECONDS}" \
        --max-filesize 65536 "${base_url}/models" 2>/dev/null)"; then
        :
    else
        status="$?"
        if [ "${status}" -eq 22 ]; then
            return 10
        fi
        return 11
    fi

    case "${models}" in
        *"\"id\":\"${model}\""*|*"\"id\": \"${model}\""*) return 0 ;;
    esac
    return 10
}

endpoint_broker_emit_route_rejection() {
    local route="$1"
    local category="$2"
    printf '{"type":"route-rejected","route":"%s","category":"%s"}\n' \
        "$(json_escape "${route}")" "$(json_escape "${category}")"
}
