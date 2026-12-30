package com.pocketnt.app;

import android.graphics.Bitmap;
import android.graphics.ColorSpace;
import android.hardware.HardwareBuffer;
import android.os.Handler;
import android.os.Looper;
import android.os.Message;
import android.os.SystemClock;
import android.util.Log;

/**
 * Receives AHardwareBuffer-backed frames directly from pntgpu via libpntbuf.so
 * over an abstract Unix domain socket (zero CPU readback / zero memfd copy).
 */
final class ZeroCopy {
    interface Listener {
        void onZcFrame(int slot, int gen, Bitmap frame);
        void onZcReset();
    }

    private static final boolean AVAILABLE;
    private static final int SLOTS = 3;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());

    static {
        boolean ok = false;
        try {
            System.loadLibrary("pntbuf");
            ok = true;
        } catch (Throwable t) {
            Log.w(Kernel.TAG, "[zc] libpntbuf unavailable: " + t);
        }
        AVAILABLE = ok;
    }

    private static native int listen(String name);
    private static native int accept(int serverFd);
    private static native int recvMsg(int fd, int[] out5);
    private static native HardwareBuffer recvBuffer(int fd);
    private static native void sendPair(int fd, int kind, int arg);
    private static native void closeFd(int fd);

    private final String socketName;
    private final Listener listener;
    private final Object lock = new Object();
    private final HardwareBuffer[] raw = new HardwareBuffer[SLOTS];
    private final Bitmap[] bitmaps = new Bitmap[SLOTS];
    private volatile boolean open = true;
    private volatile boolean active = true;
    private volatile int serverFd = -1;
    private volatile int clientFd = -1;
    private volatile int clientGen;

    private long perfWinMs;
    private int perfFrames;

    static ZeroCopy start(String socketName, Listener listener) {
        if (!AVAILABLE || socketName == null || socketName.isEmpty()) return null;
        int srv = listen(socketName);
        if (srv < 0) {
            Log.w(Kernel.TAG, "[zc] listen failed for " + socketName);
            return null;
        }
        ZeroCopy zc = new ZeroCopy(socketName, srv, listener);
        new Thread(zc::acceptLoop, "pocketnt-zc").start();
        return zc;
    }

    private ZeroCopy(String socketName, int serverFd, Listener listener) {
        this.socketName = socketName;
        this.serverFd = serverFd;
        this.listener = listener;
    }

    String socketName() {
        return socketName;
    }

    void setActive(boolean on) {
        active = on;
        int fd = clientFd;
        if (fd >= 0) {
            synchronized (lock) {
                if (clientFd == fd) sendPair(fd, 'M', on ? 1 : 0);
            }
        }
    }

    /** Returns a slot back to pntgpu once Android has replaced it on screen. */
    void releaseAsync(int slot, int gen) {
        if (slot < 0 || slot >= SLOTS) return;
        Message m = Message.obtain(MAIN, () -> {
            synchronized (lock) {
                if (open && clientFd >= 0 && gen == clientGen) sendPair(clientFd, 'R', slot);
            }
        });
        m.setAsynchronous(true);
        MAIN.sendMessage(m);
    }

    void releaseImmediate(int slot, int gen) {
        if (slot < 0 || slot >= SLOTS) return;
        synchronized (lock) {
            if (open && clientFd >= 0 && gen == clientGen) sendPair(clientFd, 'R', slot);
        }
    }

    void close() {
        open = false;
        int srv, cli;
        synchronized (lock) {
            srv = serverFd;
            serverFd = -1;
            cli = clientFd;
            clientFd = -1;
            clearSlotsLocked();
        }
        if (cli >= 0) closeFd(cli);
        if (srv >= 0) closeFd(srv);
    }

    private void clearSlotsLocked() {
        for (int i = 0; i < SLOTS; i++) {
            bitmaps[i] = null;
            if (raw[i] != null) {
                try {
                    raw[i].close();
                } catch (RuntimeException ignored) {
                }
                raw[i] = null;
            }
        }
    }

    private void acceptLoop() {
        while (open) {
            int srv = serverFd;
            if (srv < 0) break;
            int cli = accept(srv);
            if (cli < 0) {
                if (open) Log.w(Kernel.TAG, "[zc] accept ended");
                break;
            }
            int prev;
            synchronized (lock) {
                prev = clientFd;
                clientFd = cli;
                clearSlotsLocked();
                sendPair(cli, 'M', active ? 1 : 0);
            }
            if (prev >= 0) closeFd(prev);
            listener.onZcReset();
            readClient(cli);
        }
    }

    private void readClient(int cli) {
        int[] msg = new int[5];
        ColorSpace srgb = ColorSpace.get(ColorSpace.Named.SRGB);
        try {
            while (open && recvMsg(cli, msg) != 0) {
                int kind = msg[0];
                int slot = msg[1];
                int gen = msg[4];
                if (kind == 'C') {
                    synchronized (lock) {
                        if (clientFd == cli) {
                            clearSlotsLocked();
                            clientGen = gen;
                        }
                    }
                    listener.onZcReset();
                } else if (kind == 'A' && slot >= 0 && slot < SLOTS) {
                    HardwareBuffer hb = recvBuffer(cli);
                    if (hb == null) {
                        Log.w(Kernel.TAG, "[zc] failed to receive HardwareBuffer slot " + slot);
                        break;
                    }
                    Bitmap bmp = Bitmap.wrapHardwareBuffer(hb, srgb);
                    if (bmp == null) {
                        hb.close();
                        Log.w(Kernel.TAG, "[zc] wrapHardwareBuffer returned null");
                        break;
                    }
                    synchronized (lock) {
                        if (clientFd == cli) {
                            if (raw[slot] != null) raw[slot].close();
                            raw[slot] = hb;
                            bitmaps[slot] = bmp;
                            clientGen = gen;
                        } else {
                            hb.close();
                        }
                    }
                } else if (kind == 'P' && slot >= 0 && slot < SLOTS) {
                    Bitmap bmp;
                    synchronized (lock) {
                        bmp = (clientFd == cli && gen == clientGen) ? bitmaps[slot] : null;
                    }
                    if (bmp == null) {
                        releaseImmediate(slot, gen);
                        continue;
                    }
                    long now = SystemClock.uptimeMillis();
                    if (perfWinMs == 0) perfWinMs = now;
                    perfFrames++;
                    if (perfFrames >= 120) {
                        long el = Math.max(1L, now - perfWinMs);
                        Log.i(Kernel.TAG, String.format(java.util.Locale.US,
                                "[zc] perf: %d frames in %d ms (%.1f fps)",
                                perfFrames, el, perfFrames * 1000.0 / el));
                        perfWinMs = now;
                        perfFrames = 0;
                    }
                    listener.onZcFrame(slot, gen, bmp);
                }
            }
        } catch (Throwable t) {
            Log.w(Kernel.TAG, "[zc] client loop error: " + t);
        } finally {
            boolean wasCurrent;
            synchronized (lock) {
                wasCurrent = (clientFd == cli);
                if (wasCurrent) {
                    clientFd = -1;
                    clearSlotsLocked();
                }
            }
            closeFd(cli);
            if (wasCurrent) listener.onZcReset();
        }
    }
}
