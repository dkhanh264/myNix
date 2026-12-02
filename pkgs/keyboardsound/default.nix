{
  lib,
  stdenv,
  pkg-config,
  makeWrapper,
  libpulseaudio,
  systemdLibs,
  libnotify,
  xdg-utils,
}:

stdenv.mkDerivation {
  pname = "keyboardsound";
  version = "1.2.0";

  src = ./.;

  nativeBuildInputs = [
    pkg-config
    makeWrapper
  ];

  buildInputs = [
    libpulseaudio
    systemdLibs
  ];

  makeFlags = [
    "PREFIX=$(out)"
    "PROFILES_DIR=$(out)/share/keyboardsound/sounds/profiles"
    "MOUSE_DIR=$(out)/share/keyboardsound/sounds/mouse"
    "ICONS_DIR=$(out)/share/keyboardsound/icons"
  ];

  postInstall = ''
    mkdir -p "$out/share/keyboardsound/sounds" "$out/share/keyboardsound/icons"
    cp -r sounds/profiles "$out/share/keyboardsound/sounds/profiles"
    cp -r sounds/mouse "$out/share/keyboardsound/sounds/mouse"
    cp -r icons/*.svg "$out/share/keyboardsound/icons/"

    wrapProgram "$out/bin/keyboardsound" \
      --set-default KEYBOARDSOUND_PROFILES_DIR "$out/share/keyboardsound/sounds/profiles" \
      --set-default KEYBOARDSOUND_MOUSE_DIR "$out/share/keyboardsound/sounds/mouse" \
      --set-default KEYBOARDSOUND_ICONS_DIR "$out/share/keyboardsound/icons" \
      --prefix PATH : "${lib.makeBinPath [ libnotify xdg-utils ]}"
  '';

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    "$out/bin/keyboardsound" --help >/dev/null
    "$out/bin/keyboardsound" self-test --offline
    runHook postInstallCheck
  '';

  meta = {
    description = "Low-latency mechanical keyboard and mouse sound daemon for Linux/Wayland";
    license = lib.licenses.mit;
    mainProgram = "keyboardsound";
    platforms = lib.platforms.linux;
  };
}
