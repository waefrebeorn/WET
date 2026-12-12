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
        Console.WriteLine("dt=" + gv.DeclaringType);
        Console.WriteLine("dt eq=" + (gv.DeclaringType == open));
        Console.WriteLine("rt=" + gv.ReflectedType);
        ConstructorInfo c = open.GetConstructors()[0];
        Console.WriteLine("ctor dt=" + c.DeclaringType);
        Console.WriteLine("ctor rt=" + c.ReflectedType);
        return 0;
    }
}
