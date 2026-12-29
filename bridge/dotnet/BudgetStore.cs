using System.Runtime.InteropServices;

namespace Atto.Workflow;

// Trusted host only. Never pass a store, callbacks or native pointers to guests.
public sealed class BudgetStore : IDisposable {
    public const int Ok=0, Fenced=1, Unauthorized=3, Exhausted=7;
    public sealed record Call(string? Action,string? Tenant,string? Run,string? Revision,long Epoch,long Version,string? Step,string? Key,string? Digest,string? Message,string? Outcome,string? Receipt);
    public interface IPolicy { bool Authorize(Call call); bool Verify(Call receipt); }
    public sealed record Budget(long Capacity,long Free,long Held,long Spent);
    public sealed class Failure(int status) : Exception("Native workflow status "+status) { public int Status {get;}=status; }
    private const string Lib="atto_workflow";
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int Auth(IntPtr c,IntPtr a,IntPtr t,IntPtr r,IntPtr v,long e,long n,IntPtr s,IntPtr k,IntPtr d,IntPtr m,IntPtr o,IntPtr p);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int Verify(IntPtr c,IntPtr t,IntPtr r,IntPtr v,IntPtr s,IntPtr k,IntPtr d,IntPtr o,IntPtr p);
    private static string? Read(IntPtr p)=>Marshal.PtrToStringUTF8(p);
    private static readonly Auth AuthorizeCallback=(c,a,t,r,v,e,n,s,k,d,m,o,p)=>{
        try {return ((IPolicy)GCHandle.FromIntPtr(c).Target!).Authorize(new(Read(a),Read(t),Read(r),Read(v),e,n,Read(s),Read(k),Read(d),Read(m),Read(o),Read(p)))?1:0;} catch {return 0;}
    };
    private static readonly Verify VerifyCallback=(c,t,r,v,s,k,d,o,p)=>{
        try {return ((IPolicy)GCHandle.FromIntPtr(c).Target!).Verify(new("verify_receipt",Read(t),Read(r),Read(v),0,0,Read(s),Read(k),Read(d),null,Read(o),Read(p)))?1:0;} catch {return 0;}
    };
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_open([MarshalAs(UnmanagedType.LPUTF8Str)] string dir,Auth auth,Verify verify,IntPtr ctx,out IntPtr h);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern void wf_close(IntPtr h);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_create_run(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_activate(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,long e,out long ne,out long nv);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_set_budget(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,long e,long n,long cap,out long nv);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_accept_budgeted_step(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,long e,long n,[MarshalAs(UnmanagedType.LPUTF8Str)] string s,[MarshalAs(UnmanagedType.LPUTF8Str)] string m,[MarshalAs(UnmanagedType.LPUTF8Str)] string k,[MarshalAs(UnmanagedType.LPUTF8Str)] string d,long cost,out long nv);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_claim_dispatch(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,long e,long n,[MarshalAs(UnmanagedType.LPUTF8Str)] string s,[MarshalAs(UnmanagedType.LPUTF8Str)] string k,[MarshalAs(UnmanagedType.LPUTF8Str)] string d,out long nv);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_reconcile(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,long e,long n,[MarshalAs(UnmanagedType.LPUTF8Str)] string s,[MarshalAs(UnmanagedType.LPUTF8Str)] string o,[MarshalAs(UnmanagedType.LPUTF8Str)] string p,out long nv);
    [DllImport(Lib,CallingConvention=CallingConvention.Cdecl)] private static extern int wf_inspect_budget(IntPtr h,[MarshalAs(UnmanagedType.LPUTF8Str)] string t,[MarshalAs(UnmanagedType.LPUTF8Str)] string r,[MarshalAs(UnmanagedType.LPUTF8Str)] string v,out long cap,out long free,out long held,out long spent);
    private readonly object gate=new();
    private IntPtr handle;
    private GCHandle context;
    private bool inside;
    private BudgetStore(){}
    private static void Check(int status){if(status!=Ok)throw new Failure(status);}
    private static string Safe(string x){ArgumentNullException.ThrowIfNull(x);if(x.Contains('\0'))throw new ArgumentException("Embedded NUL");return x;}
    public static BudgetStore Open(string directory,IPolicy policy){
        ArgumentNullException.ThrowIfNull(policy);
        var path=Safe(directory);
        var db=new BudgetStore();db.context=GCHandle.Alloc(policy);
        try{Check(wf_open(path,AuthorizeCallback,VerifyCallback,GCHandle.ToIntPtr(db.context),out db.handle));return db;}
        catch{db.context.Free();throw;}
    }
    private T Invoke<T>(Func<IntPtr,T> call){lock(gate){if(inside)throw new InvalidOperationException("Recursive native call");if(handle==IntPtr.Zero)throw new ObjectDisposedException(nameof(BudgetStore));inside=true;try{return call(handle);}finally{inside=false;}}}
    public void Create(string t,string r,string v)=>Invoke(h=>{Check(wf_create_run(h,Safe(t),Safe(r),Safe(v)));return true;});
    public (long Epoch,long Version) Activate(string t,string r,string v,long e)=>Invoke(h=>{Check(wf_activate(h,Safe(t),Safe(r),Safe(v),e,out long ne,out long nv));return(ne,nv);});
    public long SetBudget(string t,string r,string v,long e,long n,long cap)=>Invoke(h=>{Check(wf_set_budget(h,Safe(t),Safe(r),Safe(v),e,n,cap,out long nv));return nv;});
    public long Reserve(string t,string r,string v,long e,long n,string s,string m,string k,string d,long cost)=>Invoke(h=>{Check(wf_accept_budgeted_step(h,Safe(t),Safe(r),Safe(v),e,n,Safe(s),Safe(m),Safe(k),Safe(d),cost,out long nv));return nv;});
    public long Claim(string t,string r,string v,long e,long n,string s,string k,string d)=>Invoke(h=>{Check(wf_claim_dispatch(h,Safe(t),Safe(r),Safe(v),e,n,Safe(s),Safe(k),Safe(d),out long nv));return nv;});
    public long Reconcile(string t,string r,string v,long e,long n,string s,string o,string p)=>Invoke(h=>{Check(wf_reconcile(h,Safe(t),Safe(r),Safe(v),e,n,Safe(s),Safe(o),Safe(p),out long nv));return nv;});
    public Budget Inspect(string t,string r,string v)=>Invoke(h=>{Check(wf_inspect_budget(h,Safe(t),Safe(r),Safe(v),out long c,out long f,out long a,out long s));return new Budget(c,f,a,s);});
    public void Dispose(){lock(gate){if(inside)throw new InvalidOperationException("Recursive native close");if(handle==IntPtr.Zero)return;wf_close(handle);handle=IntPtr.Zero;context.Free();}}
}
