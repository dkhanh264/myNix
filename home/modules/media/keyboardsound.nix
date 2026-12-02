{ pkgs, ... }:

let
  keyboardsound = pkgs.callPackage ../../../pkgs/keyboardsound { };
in
{
  home.packages = [ keyboardsound ];

  systemd.user.services.keyboardsound = {
    Unit = {
      Description = "KeyboardSound - Low-Latency Mechanical Keyboard & Mouse Sound Daemon";
      After = [
        "graphical-session.target"
        "pipewire.service"
        "pipewire-pulse.service"
        "serpantinum.service"
      ];
      Wants = [ "pipewire-pulse.service" ];
      PartOf = [ "graphical-session.target" ];
    };

    Service = {
      ExecStart = "${keyboardsound}/bin/keyboardsound daemon";
      Restart = "always";
      RestartSec = "2s";
    };

    Install = {
      WantedBy = [ "graphical-session.target" ];
    };
  };
}
