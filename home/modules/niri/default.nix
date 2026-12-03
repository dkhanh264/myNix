{ config, lib, pkgs, ... }:
let
  ecoPkg = pkgs.callPackage ../../../pkgs/eco { };
in
{
  imports = [
    ./niri.nix
    ./hypridle.nix
  ];

  xdg.configFile."systemd/user/niri.service.d/10-gpu-select.conf".text = ''
    [Service]
    ExecStartPre=${ecoPkg}/bin/eco gpu apply
  '';

  home.activation.initNiriRenderGpu = lib.hm.dag.entryAfter [ "writeBoundary" ] ''
    run ${ecoPkg}/bin/eco gpu apply || true
  '';

  systemd.user.services.eco-daemon = {
    Unit = {
      Description = "Eco Power Management Daemon (Auto AC/Battery Profile Switcher)";
      After = [ "graphical-session.target" ];
      PartOf = [ "graphical-session.target" ];
    };

    Service = {
      ExecStart = "${ecoPkg}/bin/eco daemon";
      Restart = "always";
      RestartSec = "5s";
    };

    Install = {
      WantedBy = [ "graphical-session.target" ];
    };
  };
}
