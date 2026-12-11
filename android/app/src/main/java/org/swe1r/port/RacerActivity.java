package org.swe1r.port;

import org.libsdl.app.SDLActivity;

/**
 * The game's activity: SDL's, loading libSDL3.so and the port's libmain.so (SDL_main in
 * src/Port/port_main.c).
 */
public class RacerActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}
