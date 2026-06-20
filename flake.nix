{
  description = "wayeyes - a minimal xeyes clone for native Wayland (Cairo + wl_shm)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};
      in
      {
        packages.default = pkgs.stdenv.mkDerivation {
          pname = "wayeyes";
          version = "0.1.0";

          src = ./.;

          nativeBuildInputs = [
            pkgs.cmake
            pkgs.pkg-config
            pkgs.wayland-scanner # build-platform binary; matters for cross-compilation
          ];

          buildInputs = [
            pkgs.wayland
            pkgs.wayland-protocols
            pkgs.cairo
          ];

          meta = with pkgs.lib; {
            description = "A minimal xeyes clone for native Wayland, rendered with Cairo";
            license = licenses.mit;
            platforms = platforms.linux;
            mainProgram = "wayeyes";
          };
        };

        apps.default = flake-utils.lib.mkApp {
          drv = self.packages.${system}.default;
          name = "wayeyes";
        };

        devShells.default = pkgs.mkShell {
          inputsFrom = [ self.packages.${system}.default ];
          # Extras useful while hacking, not needed to build.
          packages = [ pkgs.clang-tools pkgs.weston ];
        };
      });
}
