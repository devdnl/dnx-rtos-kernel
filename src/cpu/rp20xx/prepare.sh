#!/usr/bin/env bash

projroot=$(pwd)
rp20xxdir="$(dirname $(realpath $0))"

cd "${rp20xxdir}/boot_stage2"
./build.sh
