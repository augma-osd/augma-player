{ pkgs ? import <nixpkgs> {} }:
pkgs.mkShell {
  nativeBuildInputs = with pkgs; [ pkg-config ] ++ lib.optionals stdenv.hostPlatform.isLinux [ wayland-scanner dpkg ];
  buildInputs = with pkgs; [ mpv-unwrapped.dev glib json_c curl fltk ] ++ lib.optionals stdenv.hostPlatform.isLinux [ wayland wayland-protocols libglvnd SDL2 ];
  shellHook = ''export PATH="$PWD/../tlvdemux/build:$PATH"'';
}
