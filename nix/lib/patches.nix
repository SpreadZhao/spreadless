{ lib }:
directory:
let
  collectPatches =
    dir:
    let
      entries = builtins.readDir dir;
      names = lib.sort builtins.lessThan (builtins.attrNames entries);
    in
    lib.concatMap (
      name:
      let
        path = dir + "/${name}";
        type = entries.${name};
      in
      if type == "directory" then
        collectPatches path
      else if type == "regular" && lib.hasSuffix ".patch" name then
        [ path ]
      else
        [ ]
    ) names;
in
collectPatches directory
