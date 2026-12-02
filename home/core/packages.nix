{
  pkgs,
  pkgs-unstable,
  codex-cli-nix,
  antigravity-nix,
  prismlauncher-cracked,
  ...
}:
{
  home.packages = with pkgs; [
    # Terminal tools
    ripgrep
    fd
    bat
    eza
    cava
    clock-rs
    trash-cli

    # Wayland essentials
    wl-clipboard
    cliphist
    grim
    slurp
    satty
    matugen
    xdg-user-dirs

    # System tray & GUI tools
    nautilus
    mesa-demos

    # Media & Recording
    imv
    gnome-sound-recorder
    wf-recorder
    gpu-screen-recorder

    # Hardware control & Audio GUI
    playerctl
    brightnessctl
    pavucontrol
    pulseaudio
    guvcview

    # Archive
    zip
    unzip

    # user apps
    (pkgs-unstable.discord-ptb.override {
      unwrappedDiscord = pkgs-unstable.discord-ptb.passthru.unwrappedDiscord.overrideAttrs (old: {
        postInstall = (old.postInstall or "") + ''
          ${pkgs.jq}/bin/jq \
            --arg modules "$out/opt/DiscordPTB/modules" \
            '. + { disableUpdater: true, localModulesRoot: $modules }' \
            "$out/opt/DiscordPTB/resources/build_info.json" > "$TMPDIR/build_info.json"
          mv "$TMPDIR/build_info.json" "$out/opt/DiscordPTB/resources/build_info.json"
        '';
      });
    })
    vesktop
    fastfetch
    nvtopPackages.nvidia
    jetbrains.idea
    brave
    papers
    anki
    weka
    localsend
    zoom-us
    obsidian
    dbeaver-bin

    (pkgs.callPackage ../../pkgs/davinci-resolve { })
    (pkgs.callPackage ../../pkgs/eco { })

    # dev
    lazydocker
    jdk21
    python3
    reqable
    gradle
    nodejs_22
    codex-cli-nix.packages.${pkgs.stdenv.hostPlatform.system}.default
    antigravity-nix.packages.${pkgs.stdenv.hostPlatform.system}.google-antigravity-cli
    antigravity-nix.packages.${pkgs.stdenv.hostPlatform.system}.default

    prismlauncher-cracked.packages.${pkgs.stdenv.hostPlatform.system}.default
  ];
}
