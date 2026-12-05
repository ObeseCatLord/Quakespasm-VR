let pkgs = import (builtins.getFlake "nixpkgs") { system = "x86_64-linux"; };
in pkgs.ericw-tools.overrideAttrs (old: rec {
  version = "2.0.0-alpha11";
  src = pkgs.fetchFromGitHub { owner = "ericwa"; repo = "ericw-tools"; rev = "2.0.0-alpha11"; fetchSubmodules = true; hash = "sha256-glu3Wdw9NYLJFSgYEHy3op+a3iUBF7Wrj1EA+GmAEKw="; };
  patches = [];
  postUnpack = "";
  postPatch = "";
  cmakeFlags = [ "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=${pkgs.gtest.src}" "-DFETCHCONTENT_FULLY_DISCONNECTED=ON" ];
  doCheck = false;
  buildInputs = [ pkgs.embree pkgs.tbb ];
  outputs = [ "out" ];
  installPhase = "mkdir -p $out/bin; for T in light qbsp vis bsputil bspinfo; do cp -a $T/$T $out/bin/ 2>/dev/null || true; done";
})
