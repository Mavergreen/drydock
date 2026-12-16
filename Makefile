# spec: README.md -- make delegates the local build and installation to CMake.
.PHONY: all test clean check-dirs
.NOTPARALLEL:

all: check-dirs
	@set -e; for d in obj out; do \
		if [ ! -d "$$d" ]; then mkdir "$$d"; touch "$$d/.drydock-build"; fi; \
	done
	cmake -S . -B obj -G "Unix Makefiles" -DCMAKE_MAKE_PROGRAM=/usr/bin/make \
		-DCMAKE_DISABLE_FIND_PACKAGE_MavericksShipyard=TRUE \
		-DDRYDOCK_STANDALONE=rewrite
	cmake --build obj
	unset DESTDIR; cmake --install obj --prefix "$$PWD/out"

test: all
	cd obj && ctest -N -L standalone | grep -q standalone_rewrite
	cd obj && ctest -L standalone --output-on-failure

check-dirs:
	@if [ -d out ] && [ ! -L out ]; then \
		links=$$(find out -type l -print) || exit 1; \
		if [ -n "$$links" ]; then echo "Refusing symlinks inside out/" >&2; exit 1; fi; \
	fi
	@for d in obj out; do \
		mark="$$d/.drydock-build"; \
		if [ -L "$$d" ] || [ -L "$$mark" ] || { [ -e "$$d" ] && [ ! -f "$$mark" ]; }; then \
			echo "Refusing to modify $$d. Use a checkout with free obj/ and out/ paths." >&2; exit 1; \
		fi; \
	done

clean: check-dirs
	rm -rf obj out
