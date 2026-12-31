import type { Element } from "./jsx-dev-runtime"

type Asset = { guid: string; assetKey: string; children: Element | Element[] }
type Slice = { key: string; localId: string }
type Gate = { op: "read"; field: "canClaim" }

function tag<P extends object>(kind: string) {
    return (props: P): Element => ({ kind, props })
}

/** Shared definition. References preserve its GUID across placements. */
export const Prefab = tag<Asset>("Prefab")
/** Static placements only. V05 stores this list as the root Prefab. */
export const Scene = tag<Asset>("Scene")
/** A template node with a texture slice. Use a persistent decimal localId. */
export const Sprite = tag<{ localId: string; image: Slice }>("Sprite")
/** The optional image belongs to this placement, independently of the template. */
export const Instance = tag<{ localId: string; prefab: Element; image?: Slice }>("Instance")

export function read(field: Gate["field"]): Gate {
    return { op: "read", field }
}

/** Use read("canClaim") for enabled. No business callback runs at build time. */
export const Button = tag<{
    id: "claim"; x: number; y: number; width: number; height: number
    enabled: Gate; action: "claim"
}>("Button")

/** This example emits on a claim click. Values are folded at build time. */
export const Burst = tag<{
    id: "stars"; on: "claim"; count: number; lifetimeMs: number
}>("Burst")
