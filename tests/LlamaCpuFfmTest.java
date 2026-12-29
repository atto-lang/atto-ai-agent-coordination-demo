// Linux x86-64 OpenJDK 21 preview FFM host fixture, not Atto Java guest parity.
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.file.Path;

public final class LlamaCpuFfmTest {
  private static final ValueLayout.OfInt I = ValueLayout.JAVA_INT;
  private static final ValueLayout.OfLong L = ValueLayout.JAVA_LONG;
  private static void check(boolean ok) { if (!ok) throw new AssertionError("ABI contract"); }
  private static MethodHandle fn(Linker linker, SymbolLookup symbols, String name, FunctionDescriptor sig) {
    return linker.downcallHandle(symbols.find(name).orElseThrow(), sig);
  }
  public static void main(String[] args) throws Throwable {
    check(args.length == 1);
    try (Arena arena = Arena.ofConfined()) {
      var linker = Linker.nativeLinker();
      var symbols = SymbolLookup.libraryLookup(Path.of(args[0]).toAbsolutePath(), arena);
      var load = fn(linker,symbols,"atto_llama_load",FunctionDescriptor.of(I,ValueLayout.ADDRESS,I));
      var open = fn(linker,symbols,"atto_llama_open",FunctionDescriptor.of(I,L,ValueLayout.ADDRESS));
      var step = fn(linker,symbols,"atto_llama_step",FunctionDescriptor.of(I,L,L,I,ValueLayout.ADDRESS));
      var close = fn(linker,symbols,"atto_llama_close",FunctionDescriptor.of(I,L,L));
      var shutdown = fn(linker,symbols,"atto_llama_shutdown",FunctionDescriptor.of(I));
      var out = arena.allocate(L); var token = arena.allocate(I);
      out.set(L,0,99L);
      check((int)open.invokeExact(1L,out)==1 && out.get(L,0)==99L);
      var path = arena.allocateUtf8String("stub");
      check((int)load.invokeExact(path,32)==0);
      check((int)open.invokeExact(1L,out)==0); long a=out.get(L,0);
      check((int)open.invokeExact(2L,out)==0); long b=out.get(L,0);
      check(a!=b);
      check((int)open.invokeExact(3L,out)==2 && out.get(L,0)==b);
      token.set(I,0,-1);
      check((int)step.invokeExact(2L,a,1,token)==1 && token.get(I,0)==-1);
      check((int)step.invokeExact(1L,a,0,token)==0 && token.get(I,0)==0);
      check((int)step.invokeExact(2L,b,1,token)==0 && token.get(I,0)==1);
      check((int)shutdown.invokeExact()==2);
      token.set(I,0,-1);
      check((int)step.invokeExact(2L,b,2,token)==3 && token.get(I,0)==-1);
      check((int)step.invokeExact(2L,b,0,token)==4 && token.get(I,0)==-1);
      check((int)close.invokeExact(1L,a)==0);
      check((int)open.invokeExact(1L,out)==0); long c=out.get(L,0);
      check(c!=a);
      check((int)step.invokeExact(1L,a,0,token)==1 && token.get(I,0)==-1);
      check((int)step.invokeExact(1L,c,1,token)==0 && token.get(I,0)==1);
      check((int)close.invokeExact(1L,c)==0 && (int)close.invokeExact(2L,b)==0);
      check((int)shutdown.invokeExact()==0);
      System.out.println("ATTO_LLAMA_JAVA_FFM_HOST_PASS");
    }
  }
}
