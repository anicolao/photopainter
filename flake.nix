{
  description = "PhotoPainter e-ink firmware development environment";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
    nixpkgs-esp-dev.url = "github:mirrexagon/nixpkgs-esp-dev";
  };

  outputs = { self, nixpkgs, flake-utils, nixpkgs-esp-dev }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};
        esp = nixpkgs-esp-dev.packages.${system};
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

        # Asset generation (fonts etc.): nix develop .#tools -c python3 tools/gen_font.py ...
        devShells.tools = pkgs.mkShell {
          buildInputs = [ (pkgs.python3.withPackages (p: [ p.pillow ])) ];
          DEJAVU = "${pkgs.dejavu_fonts}/share/fonts/truetype";
        };
      });
}
