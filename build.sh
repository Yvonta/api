#!/bin/bash
cmake -B build
cmake --build build
cmake -B build-deb -DCMAKE_BUILD_TYPE=Release
cmake --build build-deb --target package
