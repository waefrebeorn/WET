using System;
using System.Runtime.InteropServices;
using System.Reflection;

class Program
{
    [DllImport ("bah")]
    public static extern void test ();

    public static int Main ()
    {
        MethodInfo m = typeof (Program).GetMethod ("test");
        Console.WriteLine("m=" + (m == null ? "null" : m.Name));
        object[] all = m.GetCustomAttributes(false);
        Console.WriteLine("all=" + all.Length);
        for (int i = 0; i < all.Length; i++)
            Console.WriteLine("  [" + i + "] " + all[i].GetType().Name);
        DllImportAttribute dia = Attribute.GetCustomAttribute (m, typeof (DllImportAttribute)) as DllImportAttribute;
        Console.WriteLine("dia=" + (dia == null ? "null" : "ok cs=" + dia.CharSet + " entry=" + dia.EntryPoint));
        Console.WriteLine("uniC=" + typeof (Program).IsUnicodeClass);
        return 0;
    }
}
