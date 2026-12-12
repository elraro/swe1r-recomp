package org.swe1r.port;

import org.libsdl.app.SDLActivity;

/**
 * The game's activity: SDL's, loading libSDL3.so and the port's libmain.so (SDL_main in
 * src/Port/port_main.c, or src/Port/wasm/host_main.c in the 64-bit build).
 *
 * SetupActivity starts it once the game data is in place: in the app's own folder (imported
 * from the CD image) or in /storage/emulated/0/SWE1R (with the storage permission).
 */
public class RacerActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}
