using System;
using System.Collections.Generic;

public class P {
    public static void Main() {
        var def = typeof(List<>);
        var closed = typeof(List<short>);
        Console.WriteLine("def.IsGenericType=" + def.IsGenericType);
        Console.WriteLine("closed.IsGenericType=" + closed.IsGenericType);
        Console.WriteLine("defDef==closedDef=" + (def.GetGenericTypeDefinition() == closed.GetGenericTypeDefinition()));
        var pi = def.GetProperty("Item");
        Console.WriteLine("pi.DeclaringType==def=" + (pi.DeclaringType == def));
        Console.WriteLine("pi.DeclaringType.IsGenericType=" + pi.DeclaringType.IsGenericType);
        Console.WriteLine("pi.PropertyType=" + pi.PropertyType);
        Console.WriteLine("pi.PropertyType.IsGenericParameter=" + pi.PropertyType.IsGenericParameter);
    }
}
