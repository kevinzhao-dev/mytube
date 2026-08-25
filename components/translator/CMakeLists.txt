cmake_minimum_required(VERSION 3.20)

project(video_translator VERSION 0.1.0 LANGUAGES CXX)

find_package(SQLite3 REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(video_translator_core
    src/adapters.cpp
    src/audio_extractor.cpp
    src/atomic_write.cpp
    src/cli_args.cpp
    src/jsonl_segments.cpp
    src/job_db.cpp
    src/path_plan.cpp
    src/pipeline.cpp
    src/process_runner.cpp
    src/queue_containment.cpp
    src/queue_db.cpp
    src/srt_writer.cpp
    src/translator_client.cpp
    src/utf8.cpp
    src/whisper_asr.cpp
    src/whisper_json_importer.cpp
)
target_include_directories(video_translator_core PUBLIC src)
target_link_libraries(video_translator_core PUBLIC SQLite3::SQLite3)

add_executable(video-translator src/main.cpp)
target_link_libraries(video-translator PRIVATE video_translator_core)

add_executable(test_version tests/test_version.cpp)
target_include_directories(test_version PRIVATE src)

add_test(NAME test_version COMMAND test_version)

add_executable(test_path_plan tests/test_path_plan.cpp)
target_link_libraries(test_path_plan PRIVATE video_translator_core)

add_test(NAME test_path_plan COMMAND test_path_plan)

add_executable(test_srt_writer tests/test_srt_writer.cpp)
target_link_libraries(test_srt_writer PRIVATE video_translator_core)

add_test(NAME test_srt_writer COMMAND test_srt_writer)

add_executable(test_job_db tests/test_job_db.cpp)
target_link_libraries(test_job_db PRIVATE video_translator_core)

add_test(NAME test_job_db COMMAND test_job_db)

add_executable(test_queue_db tests/test_queue_db.cpp)
target_link_libraries(test_queue_db PRIVATE video_translator_core)

add_test(NAME test_queue_db COMMAND test_queue_db)

add_executable(test_jsonl_segments tests/test_jsonl_segments.cpp)
target_link_libraries(test_jsonl_segments PRIVATE video_translator_core)

add_test(NAME test_jsonl_segments COMMAND test_jsonl_segments)

add_executable(test_pipeline_fixture tests/test_pipeline_fixture.cpp)
target_link_libraries(test_pipeline_fixture PRIVATE video_translator_core)
target_compile_definitions(test_pipeline_fixture PRIVATE
    VIDEO_TRANSLATOR_BINARY="$<TARGET_FILE:video-translator>"
)
add_dependencies(test_pipeline_fixture video-translator)

add_test(NAME test_pipeline_fixture COMMAND test_pipeline_fixture)

add_executable(test_cli_args tests/test_cli_args.cpp)
target_link_libraries(test_cli_args PRIVATE video_translator_core)

add_test(NAME test_cli_args COMMAND test_cli_args)

add_executable(test_adapters tests/test_adapters.cpp)
target_link_libraries(test_adapters PRIVATE video_translator_core)

add_test(NAME test_adapters COMMAND test_adapters)

add_executable(test_process_runner tests/test_process_runner.cpp)
target_link_libraries(test_process_runner PRIVATE video_translator_core)

add_test(NAME test_process_runner COMMAND test_process_runner)

add_executable(test_audio_extractor tests/test_audio_extractor.cpp)
target_link_libraries(test_audio_extractor PRIVATE video_translator_core)

add_test(NAME test_audio_extractor COMMAND test_audio_extractor)

add_executable(test_whisper_json_importer tests/test_whisper_json_importer.cpp)
target_link_libraries(test_whisper_json_importer PRIVATE video_translator_core)

add_test(NAME test_whisper_json_importer COMMAND test_whisper_json_importer)

add_executable(test_whisper_asr tests/test_whisper_asr.cpp)
target_link_libraries(test_whisper_asr PRIVATE video_translator_core)

add_test(NAME test_whisper_asr COMMAND test_whisper_asr)

add_executable(test_translator_client tests/test_translator_client.cpp)
target_link_libraries(test_translator_client PRIVATE video_translator_core)

add_test(NAME test_translator_client COMMAND test_translator_client)

add_executable(test_run_local_pipeline_script tests/test_run_local_pipeline_script.cpp)
target_link_libraries(test_run_local_pipeline_script PRIVATE video_translator_core)
add_dependencies(test_run_local_pipeline_script video-translator)
target_compile_definitions(test_run_local_pipeline_script PRIVATE
    VIDEO_TRANSLATOR_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    VIDEO_TRANSLATOR_BINARY="$<TARGET_FILE:video-translator>"
)

add_test(NAME test_run_local_pipeline_script COMMAND test_run_local_pipeline_script)

add_executable(test_show_performance_script tests/test_show_performance_script.cpp)
target_link_libraries(test_show_performance_script PRIVATE video_translator_core)
target_compile_definitions(test_show_performance_script PRIVATE
    VIDEO_TRANSLATOR_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

add_test(NAME test_show_performance_script COMMAND test_show_performance_script)
