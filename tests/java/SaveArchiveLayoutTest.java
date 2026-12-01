package org.nx2a;
import java.io.*;
import java.nio.file.*;
public final class SaveArchiveLayoutTest {
    static final String ID = "01007EF00011E000", OTHER = "0100F2C0115B6000", USER = "1234567890ABCDEF1234567890ABCDEF", ZERO = "00000000000000000000000000000000";
    static File root;
    static void put(String path) throws Exception { File f = new File(root, path); f.getParentFile().mkdirs(); Files.write(f.toPath(), new byte[]{1}); }
    static void clear(File f) throws Exception { if(f.isDirectory()) for(File c:f.listFiles()) clear(c); Files.delete(f.toPath()); }
    static void check(String primary, String device) throws Exception {
        SaveArchiveLayout.Layout l = SaveArchiveLayout.resolve(root, ID);
        if (!new File(root, primary).getCanonicalFile().equals(l.primary == null ? null : l.primary.getCanonicalFile()) || (device == null ? l.device != null : !new File(root, device).getCanonicalFile().equals(l.device == null ? null : l.device.getCanonicalFile()))) throw new AssertionError("unexpected layout: "+l.primary+", "+l.device);
    }
    static void reject() throws Exception { try { SaveArchiveLayout.resolve(root, ID); throw new AssertionError("accepted invalid archive"); } catch(IOException expected) {} }
    static void reset() throws Exception { clear(root); root.mkdirs(); }
    public static void main(String[] args) throws Exception {
        root = Files.createTempDirectory("save-layout").toFile();
        try {
            put(ID.toLowerCase()+"/slot/save.dat"); put(OTHER+"/other.dat"); check(ID.toLowerCase(), null); reset();
            put(OTHER+"/save.dat"); reject(); reset();
            put("nand/user/save/0000000000000000/"+USER+"/"+ID+"/slot/0/save.dat"); check("nand/user/save/0000000000000000/"+USER+"/"+ID, null); reset();
            put(USER+"/"+ID+"/save.dat"); put(ZERO+"/"+ID+"/device.dat"); check(USER+"/"+ID, ZERO+"/"+ID); reset();
            put(USER+"/"+ID+"/save.dat"); put("ABCDEF1234567890ABCDEF1234567890/"+ID+"/other.dat"); reject(); reset();
            put("20261130-120000/slot/save.dat"); put("20261130-120000.device/device.dat"); check("20261130-120000", "20261130-120000.device"); reset();
            put("slot0/save.dat"); put("slot1/save.dat"); check("", null); reset();
            put("export/"+ID+"/save.dat"); check("export/"+ID, null); reset();
            put(ZERO+"/"+ID+"/device.dat"); reject(); reset();
            put(ID+"/save.dat"); put("unknown.dat"); reject(); reset();
            put("nand/user/save/0000000000000000/"+USER+"/"+OTHER+"/save.dat"); reject();
        } finally { clear(root); }
    }
}
