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

        # Asset generation (fonts etc.): nix develop .#tools -c python3 tools/gen_font.py ...
        devShells.tools = pkgs.mkShell {
          buildInputs = [ (pkgs.python3.withPackages (p: [ p.pillow ])) ];
          DEJAVU = "${pkgs.dejavu_fonts}/share/fonts/truetype";
        };
      });
}
