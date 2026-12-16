// Ghidra headless post-script: export function index + decompiled C + disassembly
// Usage: analyzeHeadless <proj> <name> -import code_0_2m.bin -processor ARM:LE:32:Cortex
//        -loader BinaryLoader -loader-baseAddr 0x08000000
//        -postScript ExportW2.java <outdir>
// NOTE: Ghidra 12.x removed Jython; this MUST be Java.
//@category W2

import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import ghidra.util.task.ConsoleTaskMonitor;
import java.io.*;
import java.nio.file.*;
import java.util.*;

public class ExportW2 extends GhidraScript {

    @Override
    public void run() throws Exception {
        String outdir = (args != null && args.length > 0) ? args[0] : ".";
        Path out = Paths.get(outdir);
        Files.createDirectories(out);

        println("W2 export: imageBase=" + currentProgram.getImageBase()
                + " lang=" + currentProgram.getLanguage().getLanguageID());

        // Decompiler
        DecompInterface decomp = new DecompInterface();
        decomp.setOptions(new DecompileOptions());
        decomp.openProgram(currentProgram);

        Listing listing = currentProgram.getListing();
        List<Function> funcs = new ArrayList<>();
        for (Function f : listing.getFunctions(true)) funcs.add(f);
        println("Total functions: " + funcs.size());

        // 1) function index TSV
        Path idx = out.resolve("w2_functions.tsv");
        try (PrintWriter pw = new PrintWriter(Files.newBufferedWriter(idx))) {
            pw.println("addr\tname\tsize\tparams\tsignature");
            for (Function f : funcs) {
                pw.println(String.format("%s\t%s\t%d\t%d\t%s",
                    f.getEntryPoint(), f.getName(), f.getBody().getNumAddresses(),
                    f.getParameterCount(), safe(f.getSignature().getPrototypeString())));
            }
        }

        // 2) decompiled C (all functions, into one big file, marked by headers)
        Path dec = out.resolve("w2_decompiled.c.txt");
        try (PrintWriter pw = new PrintWriter(Files.newBufferedWriter(dec))) {
            int ok = 0, fail = 0;
            for (Function f : funcs) {
                pw.println("\n/* ===== " + f.getEntryPoint() + "  " + f.getName()
                        + "  size=" + f.getBody().getNumAddresses() + " ===== */");
                try {
                    DecompileResults r = decomp.decompileFunction(f, 60, new ConsoleTaskMonitor());
                    if (r != null && r.decompileCompleted()) {
                        pw.println(r.getDecompiledFunction().getC());
                        ok++;
                    } else {
                        pw.println("/* DECOMPILE FAILED */");
                        fail++;
                    }
                } catch (Throwable t) {
                    pw.println("/* DECOMPILE ERROR: " + t.getClass().getSimpleName() + " */");
                    fail++;
                }
            }
            println("Decompiled OK=" + ok + " FAIL=" + fail);
        }

        // 3) disassembly with raw bytes (for address->code lookup)
        Path asm = out.resolve("w2_disasm.txt");
        try (PrintWriter pw = new PrintWriter(Files.newBufferedWriter(asm))) {
            for (Function f : funcs) {
                pw.println("\n; ===== " + f.getEntryPoint() + "  " + f.getName() + " =====");
                InstructionIterator it = listing.getInstructions(f.getBody(), true);
                while (it.hasNext()) {
                    Instruction ins = it.next();
                    pw.println(String.format("%s  %-10s %s", ins.getAddress(),
                            ins.getMnemonicString(), safe(ins.toString())));
                }
            }
        }
        decomp.dispose();
        println("W2 export DONE -> " + outdir.toAbsolutePath());
    }

    private static String safe(String s) {
        return s == null ? "" : s.replace('\n', ' ').replace('\r', ' ');
    }
}
