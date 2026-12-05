{
  description = "PhotoPainter e-ink firmware development environment";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
    nixpkgs-esp-dev.url = "github:mirrexagon/nixpkgs-esp-dev";
    # firebase-tools fails to build from current nixos-unstable on darwin; pin a known-good set
    nixpkgs-web.url = "github:NixOS/nixpkgs/9fbb54b33e91ee4ca368e35a78e0613c720600b3";
  };

  outputs = { self, nixpkgs, flake-utils, nixpkgs-esp-dev, nixpkgs-web }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};
        esp = nixpkgs-esp-dev.packages.${system};
        web = nixpkgs-web.legacyPackages.${system};

        # ESP8266 Arduino core 3.1.2 with its xtensa-lx106 toolchain, laid out
        # as an Arduino "hardware" folder (hardware/esp8266com/esp8266). Pinned
        # from the core's package_esp8266com_index.json; the macOS toolchain is
        # x86_64 (runs under Rosetta on Apple silicon).
        esp8266Toolchain = {
          "aarch64-darwin" = { host = "x86_64-apple-darwin14"; sha256 = "e58d166d4c9925585bea67b69dd82b295d86faaac2fe7c74b26ca61e87249e1d"; };
          "x86_64-darwin" = { host = "x86_64-apple-darwin14"; sha256 = "e58d166d4c9925585bea67b69dd82b295d86faaac2fe7c74b26ca61e87249e1d"; };
          "x86_64-linux" = { host = "x86_64-linux-gnu"; sha256 = "89d21f38a516e34e0bb44df7e30ef6b1bc2f7f125aae3b7986e5cae545a3ed83"; };
          "aarch64-linux" = { host = "aarch64-linux-gnu"; sha256 = "1c8a1c35a9c94e5b5e28ad44722e37724b8ea6f243a327497d1c57dc9774b1e9"; };
        }.${system} or null;
        esp8266Arduino = pkgs.stdenvNoCC.mkDerivation {
          pname = "esp8266-arduino";
          version = "3.1.2";
          src = pkgs.fetchurl {
            url = "https://github.com/esp8266/Arduino/releases/download/3.1.2/esp8266-3.1.2.zip";
            sha256 = "b3f47686d7783c120c2f10bf82788f921c53db8642cc87012599abb6e335b182";
          };
          toolchain = pkgs.fetchurl {
            url = "https://github.com/earlephilhower/esp-quick-toolchain/releases/download/3.1.0-gcc10.3/${esp8266Toolchain.host}.xtensa-lx106-elf-e5f9fec.220621.tar.gz";
            inherit (esp8266Toolchain) sha256;
          };
          nativeBuildInputs = [ pkgs.unzip ] ++ pkgs.lib.optional pkgs.stdenv.isLinux pkgs.autoPatchelfHook;
          buildInputs = pkgs.lib.optionals pkgs.stdenv.isLinux [ pkgs.stdenv.cc.cc.lib pkgs.zlib ];
          sourceRoot = "esp8266-3.1.2";
          dontConfigure = true;
          dontBuild = true;
          dontFixup = pkgs.stdenv.isDarwin;   # prebuilt Mach-O binaries: leave them alone
          installPhase = ''
            core=$out/hardware/esp8266com/esp8266
            mkdir -p $core
            cp -r . $core/
            tar xzf $toolchain -C $core/tools
            # the build hook (mkbuildoptglobals.py) leaves an existing empty
            # CommonHFile.h alone; otherwise it writes it into the read-only core
            : > $core/cores/esp8266/CommonHFile.h
          '';
        };
      in
      {
        devShells.default = pkgs.mkShell {
          buildInputs = [
            esp.esp-idf-xtensa    # ESP-IDF + xtensa (ESP32-S3) toolchain, esptool, idf.py
            pkgs.git
            pkgs.cmake
            pkgs.ninja
            pkgs.python3
          ];
          shellHook = ''
            echo "PhotoPainter dev shell: ESP-IDF $(cat $IDF_PATH/version.txt 2>/dev/null || echo '?')"
          '';
        };

        # Admin site (SvelteKit) + Firebase CLI/emulators: nix develop .#web
        devShells.web = pkgs.mkShell {
          buildInputs = [ web.nodejs_24 web.firebase-tools web.jdk21 pkgs.git pkgs.gh ];
          shellHook = ''
            export JAVA_HOME="${web.jdk21.home}"
          '';
        };

        # ESP8266 firmware for the 4.2" black/white/red panel on Waveshare's
        # e-Paper ESP8266 driver board: nix develop .#esp8266
        devShells.esp8266 = pkgs.mkShell {
          buildInputs = [ pkgs.arduino-cli pkgs.esptool (pkgs.python3.withPackages (p: [ p.pyserial ])) pkgs.git ];
          ESP8266_ARDUINO = "${esp8266Arduino}";
          CA_BUNDLE = "${pkgs.cacert}/etc/ssl/certs/ca-bundle.crt";   # TLS roots embedded by tools/gen8266.py
          shellHook = ''
            echo "ESP8266 dev shell: Arduino core ${esp8266Arduino.version}"
          '';
        };

        # Asset generation (fonts etc.): nix develop .#tools -c python3 tools/gen_font.py ...
        devShells.tools = pkgs.mkShell {
          buildInputs = [ (pkgs.python3.withPackages (p: [ p.pillow ])) ];
          DEJAVU = "${pkgs.dejavu_fonts}/share/fonts/truetype";
        };
      });
}
