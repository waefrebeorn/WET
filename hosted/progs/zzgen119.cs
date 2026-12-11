using System;
using System.Collections.Generic;

public class P {
    public static void Main() {
        var def = typeof(List<>);
        var closed = typeof(List<short>);
        Console.WriteLine("def.IsAssignableFrom(closed)=" + def.IsAssignableFrom(closed));
        Console.WriteLine("def.Equals(closedDef)=" + def.Equals(closed.GetGenericTypeDefinition()));
        Console.WriteLine("closedDef.Equals(def)=" + closed.GetGenericTypeDefinition().Equals(def));
        Console.WriteLine("def==closedDef=" + (def == closed.GetGenericTypeDefinition()));
        Console.WriteLine("def.IsGenericTypeDefinition=" + def.IsGenericTypeDefinition);
        Console.WriteLine("closed.IsGenericTypeDefinition=" + closed.IsGenericTypeDefinition);
    }
}
