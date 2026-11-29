# Contributing {#contributing}

For easy development, `nix` with [flakes support](https://nixos.wiki/wiki/Flakes) is recommended.

## Test {#development-tests}

The flake uses [drvc](https://github.com/drvlang/drvc) to build the native Meson project. It reads the source file set, system libraries, and build tools from `drvlang.json`. Enable `nix-command`, `flakes`, `ca-derivations`, `dynamic-derivations`, and `recursive-nix` on the client and daemon. The builder also needs the `recursive-nix` system feature.

Compile mmdoc and run its tests:

``` ShellSession
$ nix build
$ nix flake check
```

Run the same tests through the drvc CLI:

``` ShellSession
$ nix run github:drvlang/drvc -- test -C .
```

To use a local Meson development build:

``` ShellSession
$ mkdir build && cd build
$ meson ..
$ ninja test
```

## Format

``` ShellSession
$ nix fmt
```

## Documentation

Build the mmdoc docs to `./result` with:

``` ShellSession
$ nix develop -c doc-build
```

Continuously build the mmdoc docs and serve them on port 8000 with:

``` ShellSession
$ nix develop -c doc-watch
```

## Making a new release

1. run `./contrib/release {major.minor.patch}`. For example, `./contrib/release 0.16.0`.
2. edit commit message
3. push commit and tags to GitHub
