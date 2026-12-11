using System;
using System.Runtime.InteropServices;

[module: DefaultCharSet (CharSet.Unicode)]

[UnmanagedFunctionPointer (CallingConvention.Cdecl)]
delegate void D ();

class Program
{
    public static int Main ()
    {
        object[] a = typeof (D).GetCustomAttributes (false);
        Console.WriteLine ("n=" + a.Length);
        if (a.Length > 0) {
            UnmanagedFunctionPointerAttribute u = a[0] as UnmanagedFunctionPointerAttribute;
            Console.WriteLine ("u=" + (u == null ? "null" : "ok cc=" + u.CallingConvention + " cs=" + u.CharSet));
        }
        Console.WriteLine ("uniD=" + typeof (D).IsUnicodeClass);
        return 0;
    }
}
