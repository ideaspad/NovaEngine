import { Scene, Prefab, Instance, Sprite, Button, Burst, read } from "./nova"

// These identities have already been allocated in the V05 test project.
const blade = (localId: string) => ({ key: "gear/blade", localId })

const card = (
    <Prefab guid="c300000000000022" assetKey="unit/preview">
        <Sprite localId="1" image={blade("7")} />
    </Prefab>
)

const room = (
    <Scene guid="c300000000000021" assetKey="unit/main">
        <Instance localId="1" prefab={card} />
        <Instance localId="2" prefab={card} image={blade("8")} />
    </Scene>
)

// 'read' preserves a live input. Ordinary arithmetic runs during the build.
const starsPerRay = 3
export default [
    card, room,
    <Button id="claim" x={20} y={10} width={80} height={32}
            enabled={read("canClaim")} action="claim" />,
    <Burst id="stars" on="claim" count={4 * starsPerRay} lifetimeMs={500} />
]
