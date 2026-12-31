// What the cheats do: helpers, and the order they are registered in. The ids are the names of the
// values in games/first-strike/trainer.json.
using System;
using System.Collections.Generic;
using Blind.MVRP.Model;
using Blind.MVRP.Storage;
using Blindflug.Bots;
using Blindflug.Game.Session;
using Blindflug.GameActions;
using Blindflug.Nations;
using Blindflug.Players;
using Blindflug.Superpowers;
using UnityEngine;
using UnityEngine.SceneManagement;
using Zenject;

namespace ParadoxFirstStrike
{
    internal static partial class Cheats
    {
        private const int PLAYER = 0, UNITS = 3, WORLD = 4, GAME = 5;

        public static void Register()
        {
            RegisterPlayer();
            RegisterUnits();
            RegisterWorld();
            RegisterGame();
        }

        // ------------------------------------------------------------ registering
        private static Entry Flag(int list, string id, Action run = null, Action each = null)
        {
            Entry e = Host.Add(list, id, Kind.Flag);
            e.Run = run;
            e.Each = each;
            return e;
        }

        private static Entry Button(int list, string id, Action run, Func<bool> when = null)
        {
            Entry e = Host.Add(list, id, Kind.Button);
            e.Run = run;
            e.When = when;
            return e;
        }

        private static Entry Number(int list, string id, Kind kind, Func<double> get, Action<double> set)
        {
            Entry e = Host.Add(list, id, kind);
            e.Get = get;
            e.Set = set;
            return e;
        }

        private static Entry Setting(int list, string id, Kind kind, double normal)
        {
            Entry e = Host.Add(list, id, kind);
            e.Default = e.Value = normal;
            return e;
        }

        // ------------------------------------------------------------ the game, looked up once a frame
        // The game plays alone in one scene and online in another.
        private const string SoloScene = "GameScene", OnlineScene = "ClientGameScene";

        // An online match is on: every cheat is off and says why.
        internal static bool Online { get; private set; }

        // Only true once the match has proven to be a single player one.
        internal static bool InWorld { get; private set; }

        private static SceneContext context;
        private static ISingletonStorage<IGameSession> sessions;
        private static IGameSession session;
        private static ISuperpower mine;
        private static long nextSearch;

        internal static void Look()
        {
            InWorld = false;
            session = null;
            mine = null;
            Online = SceneManager.GetSceneByName(OnlineScene).isLoaded;
            if (Online) return;
            if (context == null && !FindMatch()) return;
            session = sessions.Value;
            IGameSessionDescription description = session?.Description;
            if (description == null) return;
            if (description.IsMultiplayer())
            {
                Online = true;
                return;
            }
            mine = session.GetLocalPlayer()?.Superpower;
            InWorld = mine != null && mine.Effects != null && mine.Nations != null;
        }

        private static bool FindMatch()
        {
            context = null;
            sessions = null;
            if (Host.Clock() < nextSearch) return false;
            nextSearch = Host.Clock() + 500;
            Scene scene = SceneManager.GetSceneByName(SoloScene);
            if (!scene.isLoaded) return false;
            foreach (GameObject root in scene.GetRootGameObjects())
                foreach (SceneContext c in root.GetComponentsInChildren<SceneContext>())
                {
                    if (!c.HasResolved) continue;
                    var s = c.Container.TryResolve<ISingletonStorage<IGameSession>>();
                    if (s == null || c.Container.TryResolve<IBotOverrides>() == null) continue;
                    context = c;
                    sessions = s;
                    return true;
                }
            return false;
        }

        // A service of the match that is on.
        internal static T Get<T>() where T : class
        {
            if (context == null) return null;
            if (!ReferenceEquals(Found<T>.In, context) || Found<T>.Service == null)
            {
                Found<T>.Service = context.Container.TryResolve<T>();
                Found<T>.In = context;
            }
            return Found<T>.Service;
        }

        private static class Found<T> where T : class
        {
            public static SceneContext In;
            public static T Service;
        }

        private static IReadOnlyList<T> All<T>() where T : IModel
        {
            var storage = Get<IEntitiesStorage<T>>();
            return storage != null ? storage.Entities : Array.Empty<T>();
        }

        private static int MyId => mine.SuperpowerId;

        private static List<INation> MyNations() => NationsOf(mine);

        private static List<INation> NationsOf(ISuperpower power)
        {
            var list = new List<INation>();
            if (power.Nations == null) return list;
            foreach (INation n in power.Nations)
                if (n != null && n.Country != null && n.Silos != null) list.Add(n);
            return list;
        }

        internal static bool IsMine(int country)
        {
            if (mine == null) return false;
            foreach (INation n in mine.Nations)
                if (n != null && n.GraphId == country) return true;
            return false;
        }

        // Every other power that is still in the match.
        private static List<ISuperpower> Rivals()
        {
            var list = new List<ISuperpower>();
            foreach (IPlayer p in session.Players)
                if (p?.Superpower != null && p.Superpower.IsAlive && p.Superpower.SuperpowerId != MyId) list.Add(p.Superpower);
            return list;
        }

        // Lets a job end now, the way it would have ended by itself.
        private static void Finish(IGameAction a)
        {
            if (a == null || a.State != GameActionState.Started || !a.IsActive) return;
            if (!a.IsParent)
            {
                a.Progress = 1f;
                return;
            }
            foreach (IGameAction part in new List<IGameAction>(a.InnerActions)) Finish(part);
        }

        internal static void Tell(string text) => Debug.Log("[Paradox] " + text);
    }
}
