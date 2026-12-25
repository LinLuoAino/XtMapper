package xtr.keymapper.server

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ParadiseTouchTransformTest {

    @Test
    fun portraitDeviceRotations() {
        // 自然竖屏手机：R0/R180 显示 1080x2400，R90/R270 显示 2400x1080
        assertEquals(100 to 200, ParadiseTouch.transform(100f, 200f, 1080, 2400, 0))
        assertEquals(1080 - 1 - 200 to 100, ParadiseTouch.transform(100f, 200f, 2400, 1080, 1))
        assertEquals(1080 - 1 - 100 to 2400 - 1 - 200, ParadiseTouch.transform(100f, 200f, 1080, 2400, 2))
        assertEquals(200 to 2400 - 1 - 100, ParadiseTouch.transform(100f, 200f, 2400, 1080, 3))
    }

    @Test
    fun landscapeDeviceRotations() {
        // 自然横屏平板：R0/R180 显示 2400x1080，R90/R270 显示 1080x2400
        assertEquals(200 to 100, ParadiseTouch.transform(100f, 200f, 2400, 1080, 0))
        assertEquals(100 to 2400 - 1 - 200, ParadiseTouch.transform(100f, 200f, 1080, 2400, 1))
        assertEquals(1080 - 1 - 200 to 2400 - 1 - 100, ParadiseTouch.transform(100f, 200f, 2400, 1080, 2))
        assertEquals(1080 - 1 - 100 to 200, ParadiseTouch.transform(100f, 200f, 1080, 2400, 3))
    }

    @Test
    fun outputStaysInsideDeviceFrame() {
        // 输出始终落在 (短边, 长边) 范围内
        for ((w, h) in listOf(1080 to 2400, 2400 to 1080)) {
            for (rotation in 0..3) {
                for ((x, y) in listOf(-50f to -50f, 0f to 0f, w - 1f to h - 1f, w + 100f to h + 100f)) {
                    val (px, py) = ParadiseTouch.transform(x, y, w, h, rotation)
                    assertTrue(px in 0 until minOf(w, h))
                    assertTrue(py in 0 until maxOf(w, h))
                }
            }
        }
    }
}
