{ pkgs ? import <nixpkgs> {} }:
pkgs.mkShell {
  nativeBuildInputs = with pkgs; [ pkg-config ] ++ lib.optionals stdenv.hostPlatform.isLinux [ wayland-scanner dpkg ];
  buildInputs = with pkgs; [ mpv-unwrapped.dev curl fltk ] ++ lib.optionals stdenv.hostPlatform.isLinux [ wayland wayland-protocols libglvnd SDL2 ];
  shellHook = ''
    export DTV_ROOT="''${DTV_ROOT:-${toString ./.}/../../dtv}"
    export AUGMA_PROTOCOL_DIR="''${AUGMA_PROTOCOL_DIR:-${toString ./.}/../augma-protocol}"
    export PATH="$DTV_ROOT/tlvdemux/build:$PATH"
  '';
}
