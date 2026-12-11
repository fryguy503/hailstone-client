# MSVC under Wine (msvc-wine), for the same compiler as CI's windows-msvc leg (docs/ci.md "MSVC under Wine").
# Built on the Linux image: docker build -t hailstone-linux-build:24.04 -f tools/docker/linux.Dockerfile tools/docker
# winbind is there because CMake's first test compiles write separate PDB files, which need it under Wine.
# wine32 too: without it wineboot stops at syswow64\rundll32.exe before it writes the user's environment, so Wine has no
# TEMP and cl fails with D8037 "cannot create temporary il file".
# BASE: compose.yaml builds on its own Linux image (hailstone-compose-linux:24.04).
ARG BASE=hailstone-linux-build:24.04
FROM ${BASE}
# apt-get-rounds comes with the Linux image (linux.Dockerfile): what the snapshot archive refuses is fetched again.
# The Linux image's first step takes ca-certificates, and with it openssl and libssl3t64, from the live archive (the
# snapshot service is HTTPS only), so they can be newer than the snapshot has; wine32:i386 then needs libssl3t64:i386 at
# that same version, which the snapshot lacks ("not installable"). Ranking the archive's versions above the installed
# ones (above 1000: apt may go back) brings libssl3t64 to the snapshot's version on both architectures; apt-get -y does
# that only when downgrades are allowed (here, by configuration: apt-get-rounds stays as the Linux image has it).
RUN dpkg --add-architecture i386 \
    && printf '%s\n' 'Package: *' 'Pin: release o=Ubuntu' 'Pin-Priority: 1001' > /etc/apt/preferences.d/snapshot \
    && echo 'APT::Get::allow-downgrades "true";' > /etc/apt/apt.conf.d/81downgrades \
    && apt-get-rounds wine64 wine wine32:i386 msitools procps winbind
