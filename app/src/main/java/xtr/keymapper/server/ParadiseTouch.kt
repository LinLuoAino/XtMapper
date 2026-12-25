package xtr.keymapper.server

import xtr.keymapper.log.XtLogger

/** JNI 入口，对应 app/src/main/cpp/paradise_touch_jni.cpp（仅 arm64-v8a 构建） */
internal object ParadiseTouchNative {
    @Volatile
    private var loaded = false

    fun ensureLoaded(): Boolean {
        if (loaded) return true
        return try {
            System.loadLibrary("paradise_touch")
            loaded = true
            true
        } catch (t: Throwable) {
            XtLogger.warn(RemoteService.TAG, "paradise_touch native library unavailable", t)
            false
        }
    }

    @JvmStatic external fun nativeConnect(width: Int, height: Int): Boolean
    @JvmStatic external fun nativeDown(slot: Int, x: Int, y: Int): Boolean
    @JvmStatic external fun nativeMove(slot: Int, x: Int, y: Int): Boolean
    @JvmStatic external fun nativeUp(slot: Int): Boolean
    @JvmStatic external fun nativeRelease()
}

/**
 * Paradise 驱动触摸后端（仅在 root server 进程内使用）。
 *
 * - XtMapper 的 pointerId 在按下时分配一个空闲驱动槽位（0..9），
 *   down/move/up 始终按该映射下发；抬起后槽位归还。
 * - 输入坐标是当前方向的显示坐标，下发前逆变换到驱动期望的
 *   “短边 X / 长边 Y” 设备坐标系（paradise_api 内部再按原生 ABS 范围换算）。
 */
internal class ParadiseTouch(
    private val screenWidth: Int,
    private val screenHeight: Int,
    private val rotation: Int,
) : AutoCloseable {
    private val lock = Any()
    private val slotByPointer = HashMap<Int, Int>()
    private val pointerBySlot = IntArray(MAX_SLOTS) { NO_POINTER }

    val connected: Boolean = ParadiseTouchNative.ensureLoaded() &&
        runCatching { ParadiseTouchNative.nativeConnect(screenWidth, screenHeight) }.getOrDefault(false)

    fun down(pointerId: Int, x: Float, y: Float): Boolean = synchronized(lock) {
        if (!connected) return false
        if (slotByPointer.containsKey(pointerId)) return moveLocked(pointerId, x, y)
        val slot = (0 until MAX_SLOTS).firstOrNull { pointerBySlot[it] == NO_POINTER } ?: return false
        val (px, py) = toDeviceFrame(x, y)
        val ok = runCatching { ParadiseTouchNative.nativeDown(slot, px, py) }.getOrDefault(false)
        if (!ok) return false
        pointerBySlot[slot] = pointerId
        slotByPointer[pointerId] = slot
        true
    }

    fun move(pointerId: Int, x: Float, y: Float): Boolean = synchronized(lock) { moveLocked(pointerId, x, y) }

    fun up(pointerId: Int): Boolean = synchronized(lock) {
        if (!connected) return false
        val slot = slotByPointer.remove(pointerId) ?: return false
        pointerBySlot[slot] = NO_POINTER
        runCatching { ParadiseTouchNative.nativeUp(slot) }.getOrDefault(false)
    }

    /** 抬起所有自己按下的触点（连接保持，下次按下复用） */
    fun cancelAll() {
        synchronized(lock) {
            if (!connected) return
            for (slot in 0 until MAX_SLOTS) {
                if (pointerBySlot[slot] != NO_POINTER) {
                    pointerBySlot[slot] = NO_POINTER
                    runCatching { ParadiseTouchNative.nativeUp(slot) }
                }
            }
            slotByPointer.clear()
        }
    }

    override fun close() {
        cancelAll()
        synchronized(lock) {
            if (connected) runCatching { ParadiseTouchNative.nativeRelease() }
        }
    }

    private fun moveLocked(pointerId: Int, x: Float, y: Float): Boolean {
        if (!connected) return false
        val slot = slotByPointer[pointerId] ?: return false
        val (px, py) = toDeviceFrame(x, y)
        return runCatching { ParadiseTouchNative.nativeMove(slot, px, py) }.getOrDefault(false)
    }

    private fun toDeviceFrame(x: Float, y: Float): Pair<Int, Int> =
        transform(x, y, screenWidth, screenHeight, rotation)

    companion object {
        private const val MAX_SLOTS = 10
        private const val NO_POINTER = -1

        /**
         * 显示坐标 → paradise 屏幕坐标（短边 X、长边 Y，即设备自然方向坐标系）。
         * 对 AOSP InputReader 的 raw→display 旋转（ui::Transform）做逆变换，
         * S=短边边长，L=长边边长，rotation 为 Surface.ROTATION_*：
         *   自然竖屏：R0=(x,y) R90=(S-1-y,x) R180=(S-1-x,L-1-y) R270=(y,L-1-x)
         *   自然横屏：R0=(y,x) R90=(x,L-1-y)  R180=(S-1-y,L-1-x) R270=(S-1-x,y)
         */
        internal fun transform(x: Float, y: Float, screenWidth: Int, screenHeight: Int, rotation: Int): Pair<Int, Int> {
            if (screenWidth <= 1 || screenHeight <= 1) return 0 to 0
            val xi = x.toInt().coerceIn(0, screenWidth - 1)
            val yi = y.toInt().coerceIn(0, screenHeight - 1)
            val shortEdge = minOf(screenWidth, screenHeight)
            val longEdge = maxOf(screenWidth, screenHeight)
            val naturalPortrait =
                (rotation == 0 || rotation == 2) == (screenWidth < screenHeight)
            val px: Int
            val py: Int
            if (naturalPortrait) {
                when (rotation) {
                    1 -> { px = shortEdge - 1 - yi; py = xi }
                    2 -> { px = shortEdge - 1 - xi; py = longEdge - 1 - yi }
                    3 -> { px = yi; py = longEdge - 1 - xi }
                    else -> { px = xi; py = yi }
                }
            } else {
                when (rotation) {
                    1 -> { px = xi; py = longEdge - 1 - yi }
                    2 -> { px = shortEdge - 1 - yi; py = longEdge - 1 - xi }
                    3 -> { px = shortEdge - 1 - xi; py = yi }
                    else -> { px = yi; py = xi }
                }
            }
            return px.coerceIn(0, shortEdge - 1) to py.coerceIn(0, longEdge - 1)
        }
    }
}
