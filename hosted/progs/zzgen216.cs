using System;
using System.Reflection;

public static class Program
{
    public static int Main()
    {
        Type open = typeof(Nullable<>);
        MethodInfo gv = null;
        foreach (MethodInfo m in open.GetMethods())
        {
            if (m.Name == "get_Value") gv = m;
        }
        Console.WriteLine("open gv=" + (gv == null ? "null" : gv.ToString()));
        if (gv != null) Console.WriteLine("open dt eq=" + (gv.DeclaringType == open) + " dt=" + gv.DeclaringType + " rt=" + gv.ReflectedType);
        Type closed = typeof(int?);
        MethodInfo gv2 = null;
        foreach (MethodInfo m in closed.GetMethods())
        {
            if (m.Name == "get_Value") gv2 = m;
        }
        Console.WriteLine("closed dt eq=" + (gv2.DeclaringType == closed));
        ConstructorInfo c = open.GetConstructors()[0];
        Console.WriteLine("ctor dt eq=" + (c.DeclaringType == open) + " name eq=" + (c.Name == ".ctor"));
        Type tnull = typeof(Nullable<>);
        Console.WriteLine("self eq=" + (tnull == open));
        return 0;
    }
}
