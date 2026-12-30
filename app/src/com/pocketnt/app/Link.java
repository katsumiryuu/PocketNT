package com.pocketnt.app;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.net.LocalSocket;
import android.net.LocalSocketAddress;
import android.os.Handler;
import android.os.Looper;
import android.os.Message;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The app's end of the session host's socket (kernel/src/win32k/host.cpp describes the
 * protocol): the frame is shared memory the host composes into, told apart by dirty
 * rectangles; input, clipboard text and programs to start go back as lines.
 */
final class Link {
    /** What the host says; all of it on the link's thread. */
    interface Listener {
        /** A part of the frame changed, or the frame is new. */
        default void onFrame(Bitmap frame) { }

        /** Whether zero-copy AHardwareBuffer frames are active for the desktop. */
        default void onZcMode(boolean on, int width, int height) { }

        /** Where the caret is, and the window it is in; empty when there is none. */
        default void onCaret(Rect caret, Rect window) { }

        /** Whether a finger that moves drags what is at this place, or scrolls. */
        default void onTouchKind(boolean drags, int x, int y) { }

        /** The pointer's shape, one of Windows' IDC_ numbers. */
        default void onPointerShape(int shape) { }

        /** Where the pointer is now, in Windows pixels; buttons: 1 left, 2 right, 4 middle. */
        default void onCursor(int x, int y, int buttons) { }

        /** Where a mouse can go, in Windows pixels: a program may keep it in. */
        default void onCursorClip(Rect clip) { }

        /** A view's window was closed, or minimized. */
        default void onWindowGone() { }

        default void onWindowMinimized() { }

        // For the desktop's link only.

        /** A program lets a game controller shake: its number, the heavy motor and the light one, 0 to 255. */
        default void onRumble(int pad, int strong, int weak) { }

        default void onImage(String line) { }

        default void onClipboard(String text) { }

        /** A window is new, or has another title or state. */
        default void onWindow(long hwnd, boolean minimized, String program, String title) { }

        default void onWindowEnded(long hwnd) { }

        /** This window is in front now, 0 if none is; it may be one that has a view. */
        default void onFront(long hwnd, boolean hasView) { }

        default void onIcon(long hwnd, Bitmap icon) { }

        /** The shell is there: Start and the taskbar. */
        default void onShell() { }

        /** A program records sound. */
        default void onRecording() { }

        /** A program needs the screen to stay on, as for a video, or no more. */
        default void onStayAwake(boolean on) { }

        /** The user wants the app's menu, or a file, or a web address, opened or shared by an app. */
        default void onHandOver(String verb, String what) { }

        /** Windows was shut down, or is to start again. */
        default void onEnded(boolean restart) { }

        /** The session closed the connection without saying so. */
        default void onLost() { }
    }

    private final String name;
    private final Listener listener;
    private final long window;  // the one it shows alone, 0: the desktop
    private int dpi;  // desktop only, zero to keep the current DPI
    private int width, height;  // of the display, 0 while nobody sees it
    // Lines go out in order on one thread, so a drag never overtakes the tap before it.
    private final ExecutorService out = Executors.newSingleThreadExecutor();
    private volatile boolean open = true;
    private volatile boolean ended;
    private volatile LocalSocket socket;
    private final Object connected = new Object();

    private static final int POOL = 3;
    private static final Paint SRC_PAINT = new Paint();

    static {
        SRC_PAINT.setXfermode(new android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.SRC));
    }

    private ByteBuffer sharedBytes;
    private final Bitmap[] pool = new Bitmap[POOL];
    private final Canvas[] canvases = new Canvas[POOL];
    private final Rect[] changedSince = {new Rect(), new Rect(), new Rect()};
    private int curIdx;
    private volatile Bitmap frame;
    private ByteBuffer patchBytes;
    private Bitmap patch;
    private int strideBytes;
    private int frameW, frameH;

    Link(String name, long window, int width, int height, Listener listener) {
        this.name = name;
        this.window = window;
        this.width = width;
        this.height = height;
        this.listener = listener;
        new Thread(this::run, "pocketnt-link").start();
    }

    /** The display has another size now; 0, 0 when nobody sees it. */
    void size(int w, int h) {
        size(w, h, 0);
    }

    void size(int w, int h, int nextDpi) {
        synchronized (this) {
            if (w == width && h == height && dpi == nextDpi) return;
            dpi = nextDpi;
            width = w;
            height = h;
        }
        send(hello());
    }

    private synchronized String hello() {
        return (window == 0 ? "z " : "v " + window + " ") + width + " " + height + (dpi > 0 ? " " + dpi : "");
    }

    // Only the desktop link may stop the private process group of its
    // own child. Never signal a group inherited from the Android app.
    boolean signalGroup(boolean stop) {
        LocalSocket s = socket;
        if (window != 0 || s == null || !open) return false;
        try {
            android.net.Credentials host = s.getPeerCredentials();
            int pid = host.getPid();
            if (pid <= 1 || host.getUid() != android.os.Process.myUid()) return false;
            try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.FileReader("/proc/" + pid + "/stat"))) {
                String stat = in.readLine();
                if (stat == null) return false;
                String[] fields = stat.substring(stat.lastIndexOf(')') + 2).split(" ", 4);
                if (fields.length < 4 || Integer.parseInt(fields[1]) != android.os.Process.myPid()
                        || Integer.parseInt(fields[2]) != pid) return false;
            }
            Os.kill(-pid, stop ? android.system.OsConstants.SIGSTOP : android.system.OsConstants.SIGCONT);
            return true;
        } catch (IOException | ErrnoException | RuntimeException e) {
            Log.w(Kernel.TAG, "session group", e);
            return false;
        }
    }

    /** Windows was shut down, and said so. */
    boolean ended() {
        return ended;
    }

    /** What the display shows, null before there is anything. */
    Bitmap frame() {
        return frame;
    }

    void close() {
        open = false;
        LocalSocket s = socket;
        try {
            if (s != null) s.close();
        } catch (IOException ignored) {
        }
        synchronized (connected) {
            connected.notifyAll();
        }
        out.shutdownNow();
    }

    private void run() {
        while (open) {
            LocalSocket s = new LocalSocket(LocalSocket.SOCKET_STREAM);
            try {
                s.connect(new LocalSocketAddress(name, LocalSocketAddress.Namespace.ABSTRACT));
                s.getOutputStream().write((hello() + "\ng\n").getBytes(StandardCharsets.UTF_8));
                synchronized (connected) {
                    socket = s;
                    connected.notifyAll();
                }
                read(s);
            } catch (IOException | RuntimeException e) {
                if (socket != null) Log.i(Kernel.TAG, "link: " + e);
            }
            boolean lost = socket != null && open && !ended;
            socket = null;
            if (lost) listener.onLost();
            try {
                s.close();
                Thread.sleep(50);  // the host is still starting, or has just ended
            } catch (IOException | InterruptedException ignored) {
            }
        }
    }

    private void read(LocalSocket s) throws IOException {
        InputStream in = s.getInputStream();
        ByteArrayOutputStream line = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        FileDescriptor fd = null;
        for (int n; open && (n = in.read(buf)) > 0; ) {
            FileDescriptor[] got = s.getAncillaryFileDescriptors();
            if (got != null && got.length > 0) fd = got[0];
            for (int i = 0; i < n; i++) {
                if (buf[i] != '\n') {
                    line.write(buf[i]);
                    continue;
                }
                String text = line.toString(StandardCharsets.UTF_8.name());
                line.reset();
                if (text.startsWith("f ")) {
                    map(text, fd);
                    fd = null;
                } else {
                    take(text);
                }
            }
        }
    }

    private static int[] numbers(String line) {
        String[] f = line.substring(2).split(" ");
        int[] v = new int[f.length];
        for (int i = 0; i < f.length; i++) v[i] = Integer.parseInt(f[i]);
        return v;
    }

    private void map(String line, FileDescriptor fd) throws IOException {
        if (fd == null) throw new IOException("no frame descriptor");
        int[] v = numbers(line);  // width, height, bytes a row, where the pixels start
        try (FileInputStream f = new FileInputStream(fd)) {
            Buffer all = f.getChannel().map(FileChannel.MapMode.READ_ONLY, 0, v[3] + (long) v[2] * v[1]);
            all.position(v[3]);
            sharedBytes = ((ByteBuffer) all).slice();
        } finally {
            try {
                Os.close(fd);
            } catch (ErrnoException ignored) {
            }
        }
        frameW = v[0];
        frameH = v[1];
        strideBytes = v[2];
        for (int i = 0; i < POOL; i++) {
            pool[i] = blank(frameW, frameH);
            canvases[i] = new Canvas(pool[i]);
            changedSince[i].setEmpty();
        }
        curIdx = 0;
        frame = pool[0];
        patch = null;
    }

    private static Bitmap blank(int w, int h) {
        Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        b.setHasAlpha(false);
        return b;
    }

    private void take(String line) {
        if (line.equals("e")) listener.onWindowGone();
        if (line.equals("m")) listener.onWindowMinimized();
        if (line.length() < 2) return;
        switch (line.charAt(0)) {
            case 'd': {
                int[] v = numbers(line);
                copy(v[0], v[1], v[2], v[3]);
                break;
            }
            case 'i': {
                int[] v = numbers(line);
                listener.onCaret(new Rect(v[0], v[1], v[0] + v[2], v[1] + v[3]),
                        new Rect(v[4], v[5], v[4] + v[6], v[5] + v[7]));
                break;
            }
            case 'g': {
                int[] v = numbers(line);
                listener.onTouchKind(v[0] == 2, v[1], v[2]);
                break;
            }
            case 'j': {
                int[] v = numbers(line);
                listener.onRumble(v[0], v[1], v[2]);
                break;
            }
            case 'q':
                listener.onPointerShape(numbers(line)[0]);
                break;
            case 'c': {
                int[] v = numbers(line);
                listener.onCursor(v[0], v[1], v[2]);
                break;
            }
            case 'k': {
                int[] v = numbers(line);
                listener.onCursorClip(new Rect(v[0], v[1], v[2], v[3]));
                break;
            }
            case 'l': {
                String[] f = line.split("\t", 3);
                int[] v = numbers(f[0]);
                listener.onWindow(v[0], v[1] != 0, f[1], f[2]);
                break;
            }
            case '-':
                listener.onWindowEnded(numbers(line)[0]);
                break;
            case 'w':
            case 'u':
                listener.onFront(numbers(line)[0], line.charAt(0) == 'u');
                break;
            case 'o': {
                String[] f = line.split(" ");
                int size = Integer.parseInt(f[2]);
                int[] px = new int[size * size];
                for (int i = 0; i < px.length; i++) px[i] = Integer.parseUnsignedInt(f[3].substring(i * 8, i * 8 + 8), 16);
                listener.onIcon(Long.parseLong(f[1]), Bitmap.createBitmap(px, size, size, Bitmap.Config.ARGB_8888));
                break;
            }
            case 'a':
                listener.onRecording();
                break;
            case 'y':
                listener.onStayAwake(numbers(line)[0] != 0);
                break;
            case 'h':
                listener.onShell();
                break;
            case 's': {
                int space = line.indexOf(' ', 2);
                if (space > 0) listener.onHandOver(line.substring(2, space), line.substring(space + 1));
                break;
            }
            case 'x':
                ended = true;
                listener.onEnded(numbers(line)[0] != 0);
                break;
            case 'I':
                listener.onImage(line);
                break;
            case 'Z': {
                int[] v = numbers(line);
                listener.onZcMode(v[0] != 0, v.length > 1 ? v[1] : 0, v.length > 2 ? v[2] : 0);
                break;
            }
            case 'p':
                listener.onClipboard(unescape(line.substring(2)));
                break;
            default:
        }
    }

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final List<Bitmap> DRAWN = new ArrayList<>();  // what Android has not taken the pixels of yet

    /**
     * Draws a frame in a view's onDraw. Android takes the pixels only after onDraw, before the main thread does anything
     * else: they stay as they are until then, or half of the next frame would be seen.
     */
    static void draw(Canvas canvas, Bitmap frame, RectF to, Paint paint) {
        synchronized (DRAWN) {
            DRAWN.add(frame);
        }
        Message taken = Message.obtain(MAIN, () -> {
            synchronized (DRAWN) {
                DRAWN.remove(frame);
                DRAWN.notifyAll();
            }
        });
        taken.setAsynchronous(true);  // the next frame does not hold it up
        MAIN.sendMessage(taken);
        canvas.drawBitmap(frame, null, to, paint);
    }

    private long perfWinNs, perfWaitNs, perfCopyNs;
    private int perfFrames, perfFull;

    /** Copies a part of the shared RGBA frame (swapped to RGBA_8888 in host.cpp via NEON) into an idle pooled bitmap, and shows it. */
    private void copy(int x, int y, int w, int h) {
        if (sharedBytes == null || frame == null || w <= 0 || h <= 0) return;
        if (x < 0 || y < 0 || x + w > frameW || y + h > frameH) return;
        final long t0 = System.nanoTime();
        final boolean full = x == 0 && y == 0 && w == frameW && h == frameH && w * 4 == strideBytes;
        final int rowBytes = w * 4;
        final int needed = rowBytes * h;
        final Rect changed = new Rect(x, y, x + w, y + h);

        if (!full) {
            if (patchBytes == null || patchBytes.capacity() < needed) patchBytes = ByteBuffer.allocateDirect(needed);
            patchBytes.clear();
            for (int j = 0; j < h; j++) {
                int off = (y + j) * strideBytes + x * 4;
                sharedBytes.limit(off + rowBytes);
                sharedBytes.position(off);
                patchBytes.put(sharedBytes);
            }
            sharedBytes.clear();
            patchBytes.flip();
            send("g");  // the host waits for it before it draws the next picture into the same memory
        }

        final long tw0 = System.nanoTime();
        int nextIdx;
        Bitmap target;
        synchronized (DRAWN) {
            nextIdx = (curIdx + 1) % POOL;
            if (DRAWN.contains(pool[nextIdx])) {
                int alt = (curIdx + 2) % POOL;
                if (!DRAWN.contains(pool[alt])) nextIdx = alt;
            }
            target = pool[nextIdx];
            try {
                while (DRAWN.contains(target)) DRAWN.wait();
            } catch (InterruptedException e) {
                if (full) send("g");
                return;
            }
        }
        final long tw1 = System.nanoTime();

        if (full) {
            sharedBytes.clear();
            target.copyPixelsFromBuffer(sharedBytes);
            send("g");
        } else {
            Rect stale = changedSince[nextIdx];
            Canvas c = canvases[nextIdx];
            if (!stale.isEmpty() && !changed.contains(stale)) {
                c.save();
                c.clipRect(stale);
                c.clipOutRect(changed);
                c.drawBitmap(pool[curIdx], 0, 0, SRC_PAINT);
                c.restore();
            }
            if (patch == null || patch.getWidth() != w || patch.getHeight() != h) patch = blank(w, h);
            patch.copyPixelsFromBuffer(patchBytes);
            c.drawBitmap(patch, x, y, SRC_PAINT);
        }

        final long t1 = System.nanoTime();
        if (perfWinNs == 0) perfWinNs = t0;
        perfWaitNs += (tw1 - tw0);
        perfCopyNs += (t1 - t0) - (tw1 - tw0);
        perfFrames++;
        if (full) perfFull++;
        if (perfFrames >= 120) {
            long el = Math.max(1L, t1 - perfWinNs);
            Log.i(Kernel.TAG, String.format(java.util.Locale.US,
                    "[link] perf: %d frames in %.0f ms (%.1f fps), avg wait=%.2f ms, copy=%.2f ms, full=%d/%d",
                    perfFrames, el / 1e6, perfFrames * 1e9 / el,
                    perfWaitNs / (1e6 * perfFrames), perfCopyNs / (1e6 * perfFrames), perfFull, perfFrames));
            perfWinNs = t1;
            perfWaitNs = perfCopyNs = 0;
            perfFrames = perfFull = 0;
        }

        changedSince[nextIdx].setEmpty();
        for (int i = 0; i < POOL; i++) {
            if (i != nextIdx) changedSince[i].union(changed);
        }
        curIdx = nextIdx;
        frame = target;
        listener.onFrame(frame);
    }

    void pointer(int x, int y, int buttons) {
        send("m " + x + " " + y + " " + buttons);
    }

    /** A mouse that says how far it went, which is more than the pointer does at the edge of the screen. */
    void pointer(int x, int y, int buttons, int dx, int dy) {
        send("m " + x + " " + y + " " + buttons + " " + dx + " " + dy);
    }

    void click(int x, int y, int button) {
        pointer(x, y, 0);
        pointer(x, y, button);
        pointer(x, y, 0);
    }

    void wheel(int delta) {
        send("w " + delta);
    }

    /** The wheel sideways; positive is to the right. */
    void wheelSideways(int delta) {
        send("h " + delta);
    }

    /** The user is here now. */
    void focus() {
        send("f");
    }

    void askForIcon(long hwnd) {
        send("o " + hwnd);
    }

    void closeWindow(long hwnd) {
        send("x " + hwnd);
    }

    void key(int vk, boolean down) {
        send("k " + vk + " " + (down ? 1 : 0));
    }

    /** A key of a keyboard, and what it types there: Windows may have another layout. */
    void key(int vk, boolean down, int types) {
        send("k " + vk + " " + (down ? 1 : 0) + (types != 0 ? " " + types : ""));
    }

    void press(int vk) {
        key(vk, true);
        key(vk, false);
    }

    void text(String s) {
        send("t " + s.replace("\n", ""));
    }

    void battery(int state) {
        send("B " + state);
    }

    /** What a game controller has pressed, see Gamepads. */
    void gamepad(String line) {
        send(line);
    }

    void image(String line) {
        send(line);
    }

    void clipboard(String s) {
        send("p " + s.replace("\\", "\\\\").replace("\r", "").replace("\n", "\\n"));
    }

    /** Starts another program on the same desktop. */
    void start(String program) {
        send("r\t" + program);
    }

    private static String unescape(String s) {
        StringBuilder b = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '\\' && i + 1 < s.length()) c = s.charAt(++i) == 'n' ? '\n' : s.charAt(i);
            b.append(c);
        }
        return b.toString();
    }

    private void send(String line) {
        if (!open) return;
        out.execute(() -> {
            try {
                synchronized (connected) {
                    while (open && socket == null) connected.wait();
                }
                LocalSocket s = socket;
                if (s == null) return;
                OutputStream o = s.getOutputStream();
                o.write((line + "\n").getBytes(StandardCharsets.UTF_8));
            } catch (IOException e) {
                Log.i(Kernel.TAG, "link: " + e);
            } catch (InterruptedException ignored) {
            }
        });
    }

    static String readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] b = new byte[4096];
        int r;
        while ((r = in.read(b)) > 0) out.write(b, 0, r);
        return out.toString(StandardCharsets.UTF_8.name());
    }
}
