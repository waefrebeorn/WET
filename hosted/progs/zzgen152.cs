using System;
using System.Threading.Tasks;
class X {
    async static Task Foo (Exception e) {
        await Task.Delay (1);
        throw e;
    }
    async static Task<int> TestMethod (Exception ex) {
        try { await Foo (ex); }
        catch (OperationCanceledException c) {
            Console.WriteLine ("same=" + (c == ex));
            Console.WriteLine ("type=" + c.GetType ());
            Console.WriteLine ("msg=" + c.Message);
            return c == ex ? 0 : 1;
        }
        return 2;
    }
    public static void Main () {
        Console.WriteLine ("r1=" + TestMethod (new OperationCanceledException ("my message")).Result);
        Console.WriteLine ("r0=" + TestMethod (new TaskCanceledException ()).Result);
    }
}
