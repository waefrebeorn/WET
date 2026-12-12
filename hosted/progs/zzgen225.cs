using System;
using System.Linq;
using System.Reflection;
class C {
    public void Boom(object a, object b) { throw new InvalidOperationException("bang"); }
    static bool RunTest(MethodInfo test) {
        try { test.Invoke(new C(), new object[]{null, null}); return true; }
        catch (Exception e) { Console.WriteLine(e.ToString()); return false; }
    }
    static int Main() {
        var tests = from t in typeof(C).GetMethods(BindingFlags.Instance|BindingFlags.NonPublic|BindingFlags.Public|BindingFlags.DeclaredOnly)
                    where t.GetParameters().Length == 2 && t.Name == "Boom"
                    select RunTest(t);
        int f = tests.Count(a => !a);
        Console.WriteLine("failures=" + f);
        return f;
    }
}
