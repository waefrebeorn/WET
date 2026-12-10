using System;
using System.Reflection;

// Devil: MakeGenericMethod clone-before-stamp regression — stamping a closed
// handle must not poison the shared definition handle's answers.
class P {
    static T Id<T>(T v) { return v; }
    static void Main() {
        MethodInfo def = typeof(P).GetMethod("Id", BindingFlags.Static | BindingFlags.NonPublic);
        Console.WriteLine(def.IsGenericMethodDefinition);
        MethodInfo closed = def.MakeGenericMethod(typeof(int));
        Console.WriteLine(closed.IsGenericMethod);
        Console.WriteLine(closed.IsGenericMethodDefinition);
        Console.WriteLine(def.IsGenericMethodDefinition);
        Console.WriteLine(closed.Invoke(null, new object[] { 5 }));
        Type[] ga = closed.GetGenericArguments();
        Console.WriteLine(ga[0].FullName);
    }
}
