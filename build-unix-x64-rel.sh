set -e

mkdir -p Build/unix-x64
cd Build/unix-x64
cmake ../../src -G"Unix Makefiles" -DASMJIT_STATIC=1 \
    -DCMAKE_BUILD_TYPE=Release
make
cd ../..

mkdir -p Build/unix-x64-tests
cd Build/unix-x64-tests
cmake ../../tests -G"Unix Makefiles" -DASMJIT_STATIC=1 \
    -DCMAKE_BUILD_TYPE=Release
make
cd ../..

python3 run_tests.py Build/unix-x64-tests
