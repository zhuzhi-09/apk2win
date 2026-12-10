package apk2win.runtime;

import android.view.SurfaceHolder;
import android.view.SurfaceView;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowSurfaceView;

/**
 * SurfaceView.getHolder() returns a holder with a real Surface (Robolectric's fake holder has
 * none), whose lifecycle GlSurfaces runs and whose frames it draws.
 */
@Implements(SurfaceView.class)
public class ShadowSurfaceViewHolder extends ShadowSurfaceView {
    private final GlSurfaces.Holder holder = new GlSurfaces.Holder();

    @Implementation
    @Override
    protected SurfaceHolder getHolder() {
        return holder;
    }
}
