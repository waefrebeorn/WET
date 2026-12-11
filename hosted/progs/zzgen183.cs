using System;

public class X { }

public class Program
{
    static void Dump(Type t, string label)
    {
        Console.WriteLine("== " + label + " " + t.FullName + " base=" +
            (t.BaseType != null ? t.BaseType.FullName : "null") +
            " isarr=" + t.IsArray + " elem=" + (t.IsArray ? t.GetElementType().FullName : "-"));
        foreach (Type i in t.GetInterfaces())
            Console.WriteLine("  " + i.FullName);
    }

    public static int Main()
    {
        Dump(typeof(X).MakeArrayType(), "mkX");
        Dump(typeof(int).MakeArrayType(), "mkint");
        Dump(typeof(int[]), "ldint");
        Dump(typeof(X[]), "ldX");
        return 0;
    }
}
