# Install {#install}

To run the flake from source, enable the [Nix features used by drvc](../contributing/index.md#development-tests):

``` ShellSession
$ nix run github:ryantm/mmdoc -- <site name> <src> <out>
```

You could install with Nix via

``` ShellSession
$ nix profile install github:ryantm/mmdoc
```

- [mmdoc is packaged in Nixpkgs](https://search.nixos.org/packages?channel=unstable&show=mmdoc&from=0&size=50&sort=relevance&type=packages&query=mmdoc)

To build from source with Meson and Ninja (requires a C23 compiler such as GCC 15+ or Clang 19+):

``` ShellSession
$ meson setup build --buildtype=release
$ meson compile -C build
$ meson install -C build
```

Packaging in other repositories is welcome and will be added here as they're made known.
