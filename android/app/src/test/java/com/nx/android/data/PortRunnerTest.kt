package com.nx.android.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** 移植命令行：APK 默认输出到游戏源文件旁边，不传额外输出目录；Auto 不传额外地址空间参数。 */
class PortRunnerTest {

    private fun args(aliasHeadroom: Int, touch: Boolean = false, fps60: Boolean = false,
                     experimental: Boolean = false, noLsfg: Boolean = false,
                     sharedFont: String = "", firmware: String = "", mtReplay: Boolean = false,
                     deviceLanguage: String = "", vulkanDriver: String = ""): List<String> =
        PortRunner.portArgs("/sdcard/game.nsp", "/keys/prod.keys", touch, fps60,
            experimental, aliasHeadroom, noLsfg, sharedFont, firmware, mtReplay, deviceLanguage, vulkanDriver)

    @Test
    fun `only successful noncancelled builds discard private products`() {
        assertTrue(PortRunner.shouldDiscardWorkspace(0, false))
        for (code in listOf(null, 1, 130, 137, 143)) {
            assertFalse(PortRunner.shouldDiscardWorkspace(code, false))
        }
        assertFalse(PortRunner.shouldDiscardWorkspace(0, true))
        assertFalse(PortRunner.shouldDiscardWorkspace(143, true))
    }

    @Test
    fun `media recovery is explicitly opt in`() {
        assertFalse(args(-1).contains("--allow-damaged-media"))
        val a = PortRunner.portArgs("/sdcard/game.nsp", "/keys/prod.keys", false, false, false, -1, false, allowDamagedMedia = true)
        assertTrue(a.contains("--allow-damaged-media"))
    }

    @Test
    fun `Auto passes no address space at all`() {
        val a = args(-1)
        assertFalse("no --alias-headroom on Auto", a.contains("--alias-headroom"))
        assertEquals(listOf("-m", "porter", "port", "/sdcard/game.nsp", "-k", "/keys/prod.keys",
            "--progress", "json", "--game-apk"), a)
    }

    @Test
    fun `the command line has no output folder`() {
        val a = args(-1)
        assertFalse("no -o on the command line", a.contains("-o"))
        assertFalse("no --out on the command line", a.contains("--out"))
    }

    @Test
    fun `selected removable destination is passed to porter`() {
        val path = "/storage/ABCD-1234/Android/data/com.nx.android/files/exports"
        val a = PortRunner.portArgs("/sdcard/game.nsp", "/keys/prod.keys", false, false, false, -1, false, outputDir = path)
        assertEquals(path, a[a.indexOf("--out") + 1])
        assertTrue(a.contains("--game-apk"))
    }

    @Test
    fun `a manual value goes on the command line`() {
        val a = args(16)
        val i = a.indexOf("--alias-headroom")
        assertTrue("the option is there", i >= 0)
        assertEquals("16", a[i + 1])
    }

    @Test
    fun `zero is a value of its own, not Auto`() {
        val a = args(0)
        val i = a.indexOf("--alias-headroom")
        assertTrue("the option is there", i >= 0)
        assertEquals("0", a[i + 1])
    }

    @Test
    fun `the other options keep their places`() {
        val a = args(-1, touch = true, fps60 = true, experimental = true, noLsfg = true)
        assertTrue(a.contains("--touch"))
        assertTrue(a.contains("--fps60"))
        assertTrue(a.contains("--experimental"))
        assertTrue(a.contains("--no-lsfg"))
    }

    /** 玩家的覆盖：自己的系统字体、整机那一份固件、多线程回放 */
    @Test
    fun `the player's own font and the firmware folder go on the command line`() {
        val a = args(-1, sharedFont = "/sdcard/font.ttf", firmware = "/data/user/0/com.nx.android/files/firmware")
        val i = a.indexOf("--shared-font")
        assertTrue("the font is there", i >= 0)
        assertEquals("/sdcard/font.ttf", a[i + 1])
        val j = a.indexOf("--firmware")
        assertTrue("the firmware folder is there", j >= 0)
        assertEquals("/data/user/0/com.nx.android/files/firmware", a[j + 1])
    }

    @Test
    fun `no font and no firmware means no options at all`() {
        val a = args(-1)
        assertFalse("no --shared-font without one", a.contains("--shared-font"))
        assertFalse("no --firmware without one", a.contains("--firmware"))
        assertFalse("no --mt-replay without it", a.contains("--mt-replay"))
    }

    @Test
    fun `the multithread replay is a switch`() {
        val a = args(-1, mtReplay = true)
        assertTrue(a.contains("--mt-replay"))
    }

    /** 手机自己的语言：游戏支持就跟着它（是一个愿望，不是要求：移植不会因此失败） */
    @Test
    fun `the phone's own language goes on the command line`() {
        val a = args(-1, deviceLanguage = "zh-CN")
        val i = a.indexOf("--language-preferred")
        assertTrue("the option is there", i >= 0)
        assertEquals("zh-CN", a[i + 1])
    }

    @Test
    fun `explicit custom driver becomes the standalone APK default`() {
        for (selected in listOf("/data/user/0/com.nx.android/files/drivers/RADV/libvulkan_radeon.so",
            "/data/user/0/com.nx.android/files/drivers/Turnip Z/vulkan.freedreno.so")) {
            val command = args(-1, vulkanDriver = selected)
            val index = command.indexOf("--vulkan-driver")
            assertTrue(index >= 0)
            assertEquals(selected, command[index + 1])
        }
    }

    @Test
    fun `unselected driver never gets packed implicitly`() {
        assertFalse(args(-1).contains("--vulkan-driver"))
    }

    @Test
    fun `no language means no option`() {
        val a = args(-1)
        assertFalse("no --language-preferred without one", a.contains("--language-preferred"))
    }
}
