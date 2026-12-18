# seen/steam

Bindings to the Steamworks flat API (`libsteam_api`) and a safe wrapper:
user info, achievements, stats, cloud storage, friends and controller
support, with interface versions and null checks handled for you.

Requests `ffi`, `unsafe` and `native-link`. The Steamworks SDK is not
redistributable: supply `libsteam_api.so` yourself. The package's tests check
the emitted IR and run against a stand-in library with the same C ABI.
