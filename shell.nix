{ pkgs ? import <nixpkgs> {} }:
pkgs.mkShell {
  nativeBuildInputs = with pkgs; [ pkg-config wayland-scanner dpkg ];
  buildInputs = with pkgs; [ mpv-unwrapped.dev wayland wayland-protocols libglvnd glib json_c curl ];
}
