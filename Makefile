# Proyecto Bolsa de Palabras (serial + MPI)
#   make         -> build/bow_serial, build/bow_mpi, build/bow_prep
#   make test    -> pruebas de identidad serial==paralelo y speed-up con varios -np
#   make clean   -> borra build/, output/ y tmp_libros/
MPICXX    ?= mpicxx
SERIALCXX ?= g++
CXXFLAGS  ?= -O3 -std=c++17 -Wall -Wextra -pedantic -DOMPI_SKIP_MPICXX -DMPICH_SKIP_MPICXX
LDLIBS     = -lcurl
HDRS       = source/tokenizer.hpp source/corpus.hpp source/matrix_io.hpp source/serial_pipeline.hpp

all: build/bow_serial build/bow_mpi build/bow_prep build/test_tokenizer

build:
	mkdir -p build

build/bow_serial: source/bow_serial.cpp $(HDRS) | build
	$(SERIALCXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

build/bow_prep: source/bow_prep.cpp $(HDRS) | build
	$(SERIALCXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

build/test_tokenizer: tests/test_tokenizer.cpp $(HDRS) | build
	$(SERIALCXX) $(CXXFLAGS) $< -o $@

build/bow_mpi: source/bow_mpi.cpp $(HDRS) | build
	$(MPICXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

test: all
	bash tests/run_tests.sh

clean:
	rm -rf build output tmp_libros tests/work

.PHONY: all test clean
