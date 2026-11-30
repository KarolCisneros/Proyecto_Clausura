# Proyecto Bolsa de Palabras (serial + MPI)
#   make         -> build/bow_serial y build/bow_mpi
#   make test    -> pruebas automáticas (serial == paralelo y bordes de chunk)
#   make clean   -> borra build/, output/ y tmp_libros/
MPICXX    ?= mpicxx
SERIALCXX ?= g++
CXXFLAGS  ?= -O3 -std=c++17 -Wall -Wextra -pedantic -DOMPI_SKIP_MPICXX -DMPICH_SKIP_MPICXX
LDLIBS     = -lcurl
HDRS       = source/tokenizer.hpp source/corpus.hpp source/matrix_io.hpp

all: build/bow_serial build/bow_mpi

build:
	mkdir -p build

build/bow_serial: source/bow_serial.cpp $(HDRS) | build
	$(SERIALCXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

build/bow_mpi: source/bow_mpi.cpp $(HDRS) | build
	$(MPICXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

# Binarios que usan sólo las pruebas (no hacen falta para correr el proyecto).
build/test_tokenizer: tests/test_tokenizer.cpp $(HDRS) | build
	$(SERIALCXX) $(CXXFLAGS) $< -o $@

build/bow_mpi_stress: source/bow_mpi.cpp $(HDRS) | build
	$(MPICXX) $(CXXFLAGS) -DBOW_MIN_CHUNK=1024 -DBOW_CHUNKS_PER_PROC=4000 $< -o $@ $(LDLIBS)

test: all build/test_tokenizer build/bow_mpi_stress
	bash tests/run_tests.sh

clean:
	rm -rf build output tmp_libros tests/work

.PHONY: all test clean
