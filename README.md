# vortex-client

This is the offical C client-library for [vortex](https://github.com/cococry/vortex), the high-performance, independent Wayland compositor written in C.
It is a wrapper around multiple [vortex protocols](https://github.com/cococry/vortex-protocols) and can be compared with a combination the X11 client library and Xcomposite, but operating a vortex server.

## Building

Make sure you have the required dependencies installed (Debian packages shown):
```console
sudo apt install build-essential meson ninja-build pkg-config libwayland-dev
```

Clone & Build:
```console
git clone https://github.com/cococry/vortex.git
cd vortex

# needs to be in $PATH
meson setup build --prefix="$HOME/.local"
meson compile -C build
meson install -C build
```

You can also build a static library by specifying `-Ddefault_library=static` in the meson setup. 

To install, use the following after building:
```console
sudo ninja -C build install
```

## Using it

If you built `vortex-client` as a shared library and installed it globally, simply compile your shell like this: 
```console
cc -o vortex-shell shell.c -lvortex-client
```

If you built statically, add `-lwayland-client`.


## Documentation

You can take a look at the [<vortex-client/vortex.h> header](https://github.com/cococry/vortex-client/blob/main/include/vortex-client/vortex.h). Every interface is documented with source code comments. 
