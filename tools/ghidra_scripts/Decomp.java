// Decompile functions by name or address and write C to a file.
// usage (headless): -postScript Decomp.java <outfile> <name-or-0xaddr> [...]
//@category Megido72
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.Symbol;

import java.io.FileWriter;
import java.io.PrintWriter;

public class Decomp extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(args[0]));
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        for (int i = 1; i < args.length; i++) {
            String key = args[i];
            Function f = null;
            if (key.startsWith("0x")) {
                Address a = toAddr(Long.parseLong(key.substring(2), 16));
                f = getFunctionContaining(a);
            } else {
                for (Symbol s : currentProgram.getSymbolTable().getSymbols(key)) {
                    f = getFunctionAt(s.getAddress());
                    if (f != null) break;
                }
                if (f == null) {
                    for (Function g : currentProgram.getFunctionManager().getFunctions(true)) {
                        if (g.getName().equals(key) || g.getName(true).equals(key)) { f = g; break; }
                    }
                }
            }
            out.println("// ===== " + key);
            if (f == null) { out.println("// not found"); continue; }
            DecompileResults r = di.decompileFunction(f, 120, monitor);
            out.println("// " + f.getName(true) + " @ " + f.getEntryPoint());
            out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// decompile failed: " + r.getErrorMessage());
        }
        out.close();
    }
}
