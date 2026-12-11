using System;
using System.Reflection;
class P {
    static void Main() {
        var evs = typeof(AppDomain).GetEvents(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance);
        Console.WriteLine("events=" + evs.Length);
        foreach (var e in evs) Console.WriteLine(e.Name + " decl=" + e.DeclaringType.Name);
        var found = typeof(AppDomain).FindMembers(MemberTypes.All,
            BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance,
            Type.FilterName, "AssemblyResolve");
        Console.WriteLine("found=" + found.Length);
        foreach (var m in found) Console.WriteLine(m.Name + " " + m.GetType().Name + " decl=" + m.DeclaringType.Name);
    }
}
