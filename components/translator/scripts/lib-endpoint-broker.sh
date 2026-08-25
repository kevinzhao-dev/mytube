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
