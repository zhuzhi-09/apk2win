import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.SystemClock;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

public final class WkgpuDemo {
    private static final String VS_SRC =
            "uniform float uAngle;\n"
            + "attribute vec2 aPos;\n"
            + "attribute vec3 aColor;\n"
            + "varying vec3 vColor;\n"
            + "void main() {\n"
            + "  float c = cos(uAngle);\n"
            + "  float s = sin(uAngle);\n"
            + "  vec2 p = vec2(aPos.x * c - aPos.y * s, aPos.x * s + aPos.y * c);\n"
            + "  gl_Position = vec4(p.x, p.y * 0.5625, 0.0, 1.0);\n"
            + "  vColor = aColor;\n"
            + "}\n";

    private static final String FS_SRC =
            "precision mediump float;\n"
            + "varying vec3 vColor;\n"
            + "void main() {\n"
            + "  gl_FragColor = vec4(vColor, 1.0);\n"
            + "}\n";

    public static void main(String[] args) {
        int frames = 120;
        String envFrames = System.getenv("WKGPU_FRAMES");
        if (envFrames != null && !envFrames.isEmpty()) {
            frames = Math.max(1, Integer.parseInt(envFrames));
        }

        EGLDisplay dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (dpy == EGL14.EGL_NO_DISPLAY) {
            throw new RuntimeException("eglGetDisplay failed");
        }
        int[] ver = new int[2];
        if (!EGL14.eglInitialize(dpy, ver, 0, ver, 1)) {
            throw new RuntimeException("eglInitialize failed: " + EGL14.eglGetError());
        }

        int[] cfgAttribs = new int[] {
                EGL14.EGL_RED_SIZE, 8,
                EGL14.EGL_GREEN_SIZE, 8,
                EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_ALPHA_SIZE, 8,
                EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_NONE
        };
        EGLConfig[] cfgs = new EGLConfig[1];
        int[] numCfg = new int[1];
        if (!EGL14.eglChooseConfig(dpy, cfgAttribs, 0, cfgs, 0, 1, numCfg, 0) || numCfg[0] == 0) {
            throw new RuntimeException("eglChooseConfig failed: " + EGL14.eglGetError());
        }

        int[] ctxAttribs = new int[] {
                EGL14.EGL_CONTEXT_CLIENT_VERSION, 2,
                EGL14.EGL_NONE
        };
        EGLContext ctx = EGL14.eglCreateContext(dpy, cfgs[0], EGL14.EGL_NO_CONTEXT, ctxAttribs, 0);
        if (ctx == EGL14.EGL_NO_CONTEXT) {
            throw new RuntimeException("eglCreateContext failed: " + EGL14.eglGetError());
        }

        int[] surfAttribs = new int[] {
                EGL14.EGL_WIDTH, 540,
                EGL14.EGL_HEIGHT, 960,
                EGL14.EGL_NONE
        };
        EGLSurface surf = EGL14.eglCreatePbufferSurface(dpy, cfgs[0], surfAttribs, 0);
        if (surf == EGL14.EGL_NO_SURFACE) {
            throw new RuntimeException("eglCreatePbufferSurface failed: " + EGL14.eglGetError());
        }

        if (!EGL14.eglMakeCurrent(dpy, surf, surf, ctx)) {
            throw new RuntimeException("eglMakeCurrent failed: " + EGL14.eglGetError());
        }

        System.out.println("[wkgpu] vendor=" + GLES20.glGetString(GLES20.GL_VENDOR)
                + " renderer=" + GLES20.glGetString(GLES20.GL_RENDERER)
                + " version=" + GLES20.glGetString(GLES20.GL_VERSION));

        int vs = compileShader(GLES20.GL_VERTEX_SHADER, VS_SRC);
        int fs = compileShader(GLES20.GL_FRAGMENT_SHADER, FS_SRC);
        int prog = GLES20.glCreateProgram();
        GLES20.glAttachShader(prog, vs);
        GLES20.glAttachShader(prog, fs);
        GLES20.glLinkProgram(prog);
        int[] linkOk = new int[1];
        GLES20.glGetProgramiv(prog, GLES20.GL_LINK_STATUS, linkOk, 0);
        if (linkOk[0] == 0) {
            throw new RuntimeException("glLinkProgram failed: " + GLES20.glGetProgramInfoLog(prog));
        }

        float[] verts = new float[] {
                0.0f, 0.72f,
                -0.65f, -0.52f,
                0.65f, -0.52f
        };
        float[] colors = new float[] {
                1.0f, 0.25f, 0.25f,
                0.20f, 0.95f, 0.45f,
                0.25f, 0.55f, 1.0f
        };
        FloatBuffer vb = makeFloatBuf(verts);
        FloatBuffer cb = makeFloatBuf(colors);

        int aPos = GLES20.glGetAttribLocation(prog, "aPos");
        int aColor = GLES20.glGetAttribLocation(prog, "aColor");
        int uAngle = GLES20.glGetUniformLocation(prog, "uAngle");

        GLES20.glViewport(0, 0, 540, 960);
        GLES20.glUseProgram(prog);
        GLES20.glEnableVertexAttribArray(aPos);
        GLES20.glVertexAttribPointer(aPos, 2, GLES20.GL_FLOAT, false, 0, vb);
        GLES20.glEnableVertexAttribArray(aColor);
        GLES20.glVertexAttribPointer(aColor, 3, GLES20.GL_FLOAT, false, 0, cb);

        long t0 = SystemClock.uptimeMillis();
        for (int i = 0; i < frames; i++) {
            float angle = i * 0.05f;
            GLES20.glUniform1f(uAngle, angle);
            GLES20.glClearColor(0.08f, 0.10f, 0.15f, 1.0f);
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            GLES20.glDrawArrays(GLES20.GL_TRIANGLES, 0, 3);
            if (!EGL14.eglSwapBuffers(dpy, surf)) {
                throw new RuntimeException("eglSwapBuffers failed at frame " + i + ": " + EGL14.eglGetError());
            }
        }
        long dt = Math.max(1L, SystemClock.uptimeMillis() - t0);
        double fps = (frames * 1000.0) / dt;
        System.out.println(String.format("[wkgpu] rendered %d frames in %d ms (%.1f FPS)", frames, dt, fps));

        EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(dpy, surf);
        EGL14.eglDestroyContext(dpy, ctx);
        EGL14.eglTerminate(dpy);
        System.out.println("[wkgpu] GPU DEMO OK");
    }

    private static int compileShader(int type, String src) {
        int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, src);
        GLES20.glCompileShader(s);
        int[] ok = new int[1];
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) {
            throw new RuntimeException("glCompileShader failed: " + GLES20.glGetShaderInfoLog(s));
        }
        return s;
    }

    private static FloatBuffer makeFloatBuf(float[] arr) {
        FloatBuffer fb = ByteBuffer.allocateDirect(arr.length * 4)
                .order(ByteOrder.nativeOrder())
                .asFloatBuffer();
        fb.put(arr);
        fb.position(0);
        return fb;
    }
}
