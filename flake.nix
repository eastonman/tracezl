{
  description = "ChampSim Trace Compression with OpenZL";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-25.11";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};

        zstdSrc = pkgs.fetchurl {
          url = "https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz";
          hash = "sha256-6zPlH0mhXgI5UM14Jcp0pKK0Pbg1SCWsJPwbfuCeb6M=";
        };

        lz4Src = pkgs.fetchurl {
          url = "https://github.com/lz4/lz4/releases/download/v1.10.0/lz4-1.10.0.tar.gz";
          hash = "sha256-U3USkEdEs14jKRIFXM+Oxm12hjn/Or5XiNkNeS7F9Is=";
        };

        openzl = pkgs.stdenv.mkDerivation {
          pname = "openzl";
          version = "0.3.0";

          src = pkgs.fetchFromGitHub {
            owner = "facebook";
            repo = "openzl";
            rev = "32246b48faee46807f84183dac4db479089f5445";
            hash = "sha256-qFIJhUucbGjaiKZF7UkTdaaH3VgZQtCBUABGy9A79jw=";
          };

          nativeBuildInputs = [ pkgs.cmake ];
          propagatedBuildInputs = [ pkgs.zstd pkgs.lz4 ];

          preConfigure = ''
            mkdir -p deps/zstd deps/lz4
            tar --strip-components=1 -xf ${zstdSrc} -C deps/zstd
            tar --strip-components=1 -xf ${lz4Src} -C deps/lz4
          '';

          postPatch = ''
            substituteInPlace build-scripts/cmake/openzl-config.cmake.in \
              --replace-fail 'set(OPENZL_PREFIX_DIR "''${PACKAGE_PREFIX_DIR}")' \
                'set(OPENZL_PREFIX_DIR "''${PACKAGE_PREFIX_DIR}")
find_dependency(Threads)
find_dependency(zstd)
find_dependency(lz4)'
            substituteInPlace tools/CMakeLists.txt \
              --replace-fail 'set(OPENZL_BUILD_ML_SELECTOR ON)' 'set(OPENZL_BUILD_ML_SELECTOR OFF)'
          '';

          cmakeFlags = [
            "-DOPENZL_BUILD_TOOLS=ON"
            "-DOPENZL_BUILD_LOGGER=ON"
            "-DOPENZL_BUILD_CLI=OFF"
            "-DOPENZL_BUILD_TESTS=OFF"
            "-DOPENZL_BUILD_BENCHMARKS=OFF"
            "-DOPENZL_BUILD_PYTHON_EXT=OFF"
            "-DOPENZL_BUILD_EXAMPLES=OFF"
            "-DOPENZL_BUILD_CUSTOM_PARSERS=OFF"
          ];

          postInstall = ''
            mkdir -p "$out/lib" "$out/include/tools"
            cp tools/training/libtools_training.a "$out/lib/"
            cp tools/io/libtools_io.a "$out/lib/"
            cp tools/logger/liblogger.a "$out/lib/"
            cp -r ../tools/* "$out/include/tools/"
            find "$out/include/tools" -type f \( -name '*.cpp' -o -name '*.c' -o -name 'CMakeLists.txt' \) -delete
          '';
        };

        mkTracezl = enableTraining:
          pkgs.stdenv.mkDerivation {
            pname = if enableTraining then "tracezl" else "tracezl-runtime";
            version = "0.2.0";

            src = ./.;

            nativeBuildInputs = [ pkgs.cmake ];
            buildInputs = [ openzl pkgs.zstd pkgs.lz4 pkgs.cli11 ];

            cmakeFlags = [
              "-DCMAKE_BUILD_TYPE=Release"
              "-DTRACEZL_ALLOW_FETCHCONTENT=OFF"
              "-DTRACEZL_ENABLE_TRAINING=${if enableTraining then "ON" else "OFF"}"
              "-DTRACEZL_BUILD_TESTS=OFF"
            ];
          };

        tracezl = mkTracezl true;
        runtime = mkTracezl false;

        formatCheck = pkgs.runCommand "tracezl-format-check" {
          nativeBuildInputs = [ pkgs.clang-tools ];
        } ''
          cd ${./.}
          find src test -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -print0 \
            | xargs -0 -r clang-format --style=file --dry-run --Werror
          touch "$out"
        '';

        buildAndTest = pkgs.stdenv.mkDerivation {
          pname = "tracezl-check";
          version = "0.2.0";

          src = ./.;

          nativeBuildInputs = [ pkgs.cmake ];
          buildInputs = [ openzl pkgs.zstd pkgs.lz4 pkgs.cli11 ];

          cmakeFlags = [
            "-DCMAKE_BUILD_TYPE=Release"
            "-DTRACEZL_ALLOW_FETCHCONTENT=OFF"
            "-DTRACEZL_ENABLE_TRAINING=ON"
            "-DTRACEZL_BUILD_TESTS=ON"
          ];

          doCheck = true;
          checkPhase = ''
            ctest --output-on-failure
            bash ../test/smoke_test.sh ./tracezl ../test/sample.trace
          '';

          installPhase = ''
            mkdir -p "$out"
          '';
        };
      in
      {
        packages = {
          inherit openzl runtime;
          default = tracezl;
        };

        checks = {
          format = formatCheck;
          build-and-test = buildAndTest;
        };

        devShells.default = pkgs.mkShell {
          buildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.gcc
            pkgs.clang-tools
            pkgs.git
            pkgs.cli11
            pkgs.zstd
            pkgs.lz4
            openzl
            pkgs.xz
            pkgs.bzip2
            pkgs.gzip
            pkgs.time
            pkgs.bc
            pkgs.python3
          ];
        };
      }
    );
}
