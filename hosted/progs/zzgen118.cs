using System;
using System.Collections.Generic;

public class P {
    static void Row(string label, Type t) {
        Console.WriteLine(label + " row=" + (t.MetadataToken & 0xFFFFFF));
    }
    public static void Main() {
        Row("List`1", typeof(List<>));
        Row("List<>.Enumerator", typeof(List<>.Enumerator));
        Row("Int16", typeof(short));
        Row("Int32", typeof(int));
        Row("Object", typeof(object));
        var lt = typeof(List<short>);
        Row("List<short>", lt);
        foreach (var nt in lt.GetNestedTypes()) Row("nested", nt);
        var ga = lt.GetGenericArguments();
        Console.WriteLine("args=" + ga.Length + " a0=" + ga[0].FullName + " row=" + (ga[0].MetadataToken & 0xFFFFFF));
        var pi = lt.GetProperty("Item");
        Console.WriteLine("Item decl=" + pi.DeclaringType.FullName + " row=" + (pi.DeclaringType.MetadataToken & 0xFFFFFF));
        Console.WriteLine("Item type=" + pi.PropertyType.FullName + " row=" + (pi.PropertyType.MetadataToken & 0xFFFFFF));
    }
}
