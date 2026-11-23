# One place for build / test / flash commands. Neovim and the terminal both call these.
set shell := ["bash", "-c"]

idf_path := env_var_or_default("IDF_PATH", home_directory() + "/esp/esp-idf-v5.5.1")
port     := env_var_or_default("PIANO_PORT", "/dev/ttyUSB0")
idf      := "source " + idf_path + "/export.sh > /dev/null && cd firmware && idf.py"

default:
    @just --list

# Unit tests of the pure C core on the PC (no board needed)
test-host:
    cmake -S firmware/test_host -B firmware/test_host/build -DIDF_PATH={{idf_path}}
    cmake --build firmware/test_host/build -j
    ctest --test-dir firmware/test_host/build --output-on-failure

amy_commit := "9cdf615da9ed8c7de85b9c71ea96f8307be5fd70"

# Get the AMY synth sources (pinned commit) into firmware/components/amy/amy
fetch-amy:
    test -d firmware/components/amy/amy/.git || git clone https://github.com/shorepine/amy.git firmware/components/amy/amy
    git -C firmware/components/amy/amy fetch --depth 200 origin
    git -C firmware/components/amy/amy checkout --detach {{amy_commit}}

# Build the ESP32-S3 firmware
build:
    {{idf}} build

# Show firmware size per part
size:
    {{idf}} size

# Flash over the DevKit "UART" USB port (PIANO_PORT, default /dev/ttyUSB0)
flash:
    {{idf}} -p {{port}} flash

# Flash, then show the log
run:
    {{idf}} -p {{port}} flash monitor

monitor:
    {{idf}} -p {{port}} monitor

menuconfig:
    {{idf}} menuconfig

# PC app: library tests (the end-to-end ones start tools/fake_piano.py)
app-test:
    cd pc-app && cargo test -p piano_protocol -p piano_core

# Python tools: codec vs protocol/test_vectors.json, fake piano
tools-test:
    python3 -m unittest discover -s tools

# Fake piano on a pty, linked at /tmp/piano64: connect the app to that port
# Bench checks M1-M7 on the real piano (or the fake); report in ~/Piano64/bench
bench *args:
    python3 tools/bench.py {{args}}

fake-piano *args:
    python3 tools/fake_piano.py --link-path /tmp/piano64 --console-path /tmp/piano64-console --demo-every-ms 1000 {{args}}

# PC app: run in dev mode
app-dev:
    cd pc-app && npm run tauri dev

# PC app: release build (needs the Tauri system libraries)
app-build:
    cd pc-app && npm run build && npm run tauri build

# All tests that run without hardware
test: test-host tools-test app-test

clean:
    rm -rf firmware/build firmware/test_host/build pc-app/target
