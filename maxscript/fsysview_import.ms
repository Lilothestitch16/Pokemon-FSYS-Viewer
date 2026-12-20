/*
    fsysview_import.ms  -  Pokemon Colosseum / XD: Gale of Darkness / Battle Revolution (.fsys) importer for 3ds Max

    Imports the models of a .fsys archive with:
      - skeleton (bones in the bind / T-pose the meshes were modelled in), drawn as yellow
        wireframe bones (or shaded bones)
      - meshes with UVs, vertex colours and Skin modifier weights
      - materials with their textures (PNG), tiling / mirroring, alpha and translucency (XLU)
      - skeletal animations (one, or all back to back with frame tags)

    The archives are decoded by fsysview.exe (the reverse-engineered reader for FSYS / LZSS,
    PKX + HSD .dat and PBR .sdr, GX textures, envelopes and animation curves). The script runs
      fsysview.exe max <file.fsys> <folder>
    which writes one .fvm file per model plus its textures as PNG, then builds the scene from it.
    The .fvm layout is described in fsysview's src/export/exporters.cpp (exportMax).

    Usage: MAXScript > Run Script... > fsysview_import.ms
           (or copy it to <3ds Max>\scripts\startup to have it at hand)
           1. Point "fsysview.exe" at the program (remembered).
           2. "Open .fsys..." converts the archive and lists its models and animations.
           3. Pick the model (Battle Revolution archives hold a normal and a shiny one),
              the animation and the options, then "Import".

    3ds Max 2014 or newer (uses .NET to run fsysview.exe).
*/
(
    global FsysViewImport
    try (destroyDialog FsysViewImport) catch ()

    local iniFile = (getDir #plugcfg) + "\\fsysview_import.ini"
    local scriptDir = (try (getFilenamePath (getSourceFileName())) catch "")

    -- ------------------------------------------------------------------ data
    struct FvmBone (name, parent, bind, rest)
    struct FvmMat (name, diffuse, ambient, specular, alpha, xlu, cutout, unlit, image, wrapS, wrapT)
    struct FvmImage (name, file, hasAlpha)
    struct FvmMesh (name, material, owner, hidden, pos, weights, uvs, colors, normals, geoFaces, uvFaces)
    struct FvmAnim (name, fps, frames, offset)
    struct FvmModel (path, folder, label, name, game, images, materials, bones, meshes, anims)

    -- ------------------------------------------------------------------ reading
    fn readMat f =
    (
        local x1 = ReadFloat f, x2 = ReadFloat f, x3 = ReadFloat f
        local y1 = ReadFloat f, y2 = ReadFloat f, y3 = ReadFloat f
        local z1 = ReadFloat f, z2 = ReadFloat f, z3 = ReadFloat f
        local t1 = ReadFloat f, t2 = ReadFloat f, t3 = ReadFloat f
        matrix3 [x1, x2, x3] [y1, y2, y3] [z1, z2, z3] [t1, t2, t3]
    )

    fn readP3 f =
    (
        local a = ReadFloat f, b = ReadFloat f, c = ReadFloat f
        [a, b, c]
    )

    fn readFvm path label =
    (
        local f = fopen path "rb"
        if f == undefined do throw ("cannot open " + path)
        local magic = ""
        for i = 1 to 4 do magic += bit.intAsChar (ReadByte f #unsigned)
        if magic != "FVM1" do (fclose f; throw (path + " is not an fsysview .fvm file"))
        local version = ReadLong f #unsigned
        if version > 2 do (fclose f; throw (path + " was written by a newer fsysview; update fsysview_import.ms"))
        local m = FvmModel path:path folder:(getFilenamePath path) label:label
        m.name = ReadString f
        m.game = ReadString f

        m.images = #()
        local n = ReadLong f #unsigned
        for i = 1 to n do
        (
            local nm = ReadString f
            local fl = ReadString f
            local ha = ReadByte f #unsigned
            append m.images (FvmImage name:nm file:fl hasAlpha:(ha != 0))
        )

        m.materials = #()
        n = ReadLong f #unsigned
        for i = 1 to n do
        (
            local mt = FvmMat name:(ReadString f)
            local r = ReadFloat f, g = ReadFloat f, b = ReadFloat f, a = ReadFloat f
            mt.diffuse = #(r, g, b, a)
            mt.ambient = readP3 f
            mt.specular = readP3 f
            mt.alpha = ReadFloat f
            mt.xlu = (ReadByte f #unsigned) != 0
            mt.cutout = (ReadByte f #unsigned) != 0
            mt.unlit = (ReadByte f #unsigned) != 0
            mt.image = ReadLong f #signed
            mt.wrapS = ReadByte f #unsigned
            mt.wrapT = ReadByte f #unsigned
            append m.materials mt
        )

        m.bones = #()
        n = ReadLong f #unsigned
        for i = 1 to n do
        (
            local bn = FvmBone name:(ReadString f)
            bn.parent = ReadLong f #signed
            bn.bind = readMat f
            bn.rest = readMat f
            append m.bones bn
        )

        m.meshes = #()
        n = ReadLong f #unsigned
        for i = 1 to n do
        (
            local me = FvmMesh name:(ReadString f)
            me.material = ReadLong f #signed
            me.owner = ReadLong f #signed
            me.hidden = (ReadByte f #unsigned) != 0
            local ng = ReadLong f #unsigned
            me.pos = #()
            me.weights = #()
            for v = 1 to ng do
            (
                append me.pos (readP3 f)
                local ni = ReadByte f #unsigned
                local ids = #(), ws = #()
                for k = 1 to ni do
                (
                    append ids ((ReadShort f #unsigned) + 1)
                    append ws (ReadFloat f)
                )
                append me.weights #(ids, ws)
            )
            local nuv = ReadLong f #unsigned
            me.uvs = #()
            for v = 1 to nuv do
            (
                local u = ReadFloat f, w = ReadFloat f
                append me.uvs [u, w, 0]
            )
            local hasColor = (ReadByte f #unsigned) != 0
            local nc = ReadLong f #unsigned
            me.colors = #()
            for v = 1 to nc do
            (
                local r = ReadFloat f, g = ReadFloat f, b = ReadFloat f, a = ReadFloat f
                append me.colors (color (r * 255) (g * 255) (b * 255) (a * 255))
            )
            me.normals = #()
            if version >= 2 do
            (
                local nn = ReadLong f #unsigned
                for v = 1 to nn do append me.normals (readP3 f)
            )
            local nt = ReadLong f #unsigned
            me.geoFaces = #()
            me.uvFaces = #()
            for t = 1 to nt do
            (
                local a = ReadLong f #unsigned, b = ReadLong f #unsigned, c = ReadLong f #unsigned
                local d = ReadLong f #unsigned, e = ReadLong f #unsigned, g = ReadLong f #unsigned
                append me.geoFaces [a + 1, b + 1, c + 1]
                append me.uvFaces [d + 1, e + 1, g + 1]
            )
            append m.meshes me
        )

        m.anims = #()
        n = ReadLong f #unsigned
        local nb = m.bones.count
        for i = 1 to n do
        (
            local an = FvmAnim name:(ReadString f)
            an.fps = ReadFloat f
            an.frames = ReadLong f #unsigned
            an.offset = ftell f
            fseek f (an.frames * nb * 48) #seek_cur  -- 12 floats per bone and frame
            append m.anims an
        )
        fclose f
        m
    )

    -- ------------------------------------------------------------------ converting
    fn runFsysview exe args =
    (
        local p = dotNetObject "System.Diagnostics.Process"
        p.StartInfo.FileName = exe
        p.StartInfo.Arguments = args
        p.StartInfo.UseShellExecute = false
        p.StartInfo.CreateNoWindow = true
        p.StartInfo.RedirectStandardOutput = true
        p.StartInfo.RedirectStandardError = true
        p.Start()
        local out = p.StandardOutput.ReadToEnd()
        local err = p.StandardError.ReadToEnd()
        p.WaitForExit()
        #(p.ExitCode, out, err)
    )

    -- returns an array of #(fvmPath, label, summary)
    fn convertFsys exe fsysPath folder =
    (
        makeDir folder all:true
        local q = "\""
        -- no trailing backslash inside quotes (it would escape the closing quote)
        local dir = trimRight folder "\\/"
        local r = runFsysview exe ("max " + q + fsysPath + q + " " + q + dir + q)
        if r[1] != 0 do throw ("fsysview could not read the archive:\n" + r[3] + r[2])
        local models = #()
        for line in (filterString r[2] "\r\n") do
        (
            local parts = filterString line "\t"
            if parts.count >= 5 and parts[1] == "FVM" do append models #(parts[3], parts[4], parts[5])
        )
        if models.count == 0 do throw ("no models were found in " + fsysPath + "\n" + r[2] + r[3])
        models
    )

    -- ------------------------------------------------------------------ building
    fn scaledMat m s =
    (
        local r = copy m
        r.row4 = r.row4 * s
        r
    )

    fn wrapCoords tex mt =
    (
        tex.coords.U_Tile = mt.wrapS != 0
        tex.coords.V_Tile = mt.wrapT != 0
        tex.coords.U_Mirror = mt.wrapS == 2
        tex.coords.V_Mirror = mt.wrapT == 2
    )

    fn makeMaterial mdl mt =
    (
        local m = StandardMaterial name:mt.name
        m.diffuse = color (mt.diffuse[1] * 255) (mt.diffuse[2] * 255) (mt.diffuse[3] * 255)
        m.ambient = color (mt.ambient.x * 255) (mt.ambient.y * 255) (mt.ambient.z * 255)
        m.specular = color (mt.specular.x * 255) (mt.specular.y * 255) (mt.specular.z * 255)
        m.opacity = mt.alpha * 100
        if mt.unlit do
        (
            m.useSelfIllumColor = false
            m.selfIllumAmount = 100
        )
        if mt.image >= 0 and mt.image < mdl.images.count do
        (
            local img = mdl.images[mt.image + 1]
            local file = mdl.folder + img.file
            local tex = Bitmaptexture filename:file name:img.name
            wrapCoords tex mt
            m.diffuseMap = tex
            showTextureMap m tex true
            -- translucent (XLU) or cut-out materials take their opacity from the texture alpha
            if img.hasAlpha and (mt.xlu or mt.cutout) do
            (
                local op = Bitmaptexture filename:file name:(img.name + "_alpha")
                op.monoOutput = 1   -- alpha
                op.alphaSource = 0  -- image alpha
                op.preMultAlpha = false
                wrapCoords op mt
                m.opacityMap = op
            )
        )
        m
    )

    -- Bone look. Wired: yellow wireframe in every viewport mode (a Standard
    -- material with Wire on, self-illuminated so lighting does not darken it),
    -- not rendered, like the skeletons other game importers make. Shaded: the
    -- default solid orange bones.
    global fsysviewWireBoneMat
    fn wireBoneMaterial =
    (
        if fsysviewWireBoneMat == undefined do
        (
            local m = StandardMaterial name:"fsysview_wire_bones"
            m.wire = true
            m.twoSided = true
            m.diffuse = color 255 255 0
            m.ambient = color 255 255 0
            m.selfIllumAmount = 100
            m.specularLevel = 0
            fsysviewWireBoneMat = m
        )
        fsysviewWireBoneMat
    )
    fn setBoneStyle bones wired =
    (
        for b in bones where isValidNode b do
        (
            if wired then
            (
                b.wirecolor = color 255 255 0
                b.material = wireBoneMaterial()
                b.renderable = false
                b.castShadows = false
                b.receiveShadows = false
            )
            else
            (
                b.wirecolor = color 230 180 60
                b.material = undefined
                b.renderable = true
                b.castShadows = true
                b.receiveShadows = true
            )
        )
    )

    fn makeBones mdl s boneSize link =
    (
        local bones = #()
        local nb = mdl.bones.count
        for i = 1 to nb do
        (
            local bn = mdl.bones[i]
            local b = BoneSys.createBone [0, 0, 0] [boneSize * 2, 0, 0] [0, 0, 1]
            b.name = bn.name
            b.width = boneSize * 0.5
            b.height = boneSize * 0.5
            b.taper = 60
            b.wirecolor = color 230 180 60
            append bones b
        )
        -- length: a Max bone is drawn along its own X axis, so it only reaches a
        -- child that lies along that axis (bind pose). Bones whose children lie
        -- elsewhere (roots, control and effect bones, joints oriented another way)
        -- keep the short default length instead of sticking out across the scene.
        for i = 1 to nb do
        (
            local len = boneSize * 2
            local m = mdl.bones[i].bind
            local axis = normalize m.row1
            local best = 1e9
            for j = 1 to nb where mdl.bones[j].parent == i - 1 do
            (
                local dv = (mdl.bones[j].bind.row4 - m.row4) * s
                local d = length dv
                if d > 0.001 and (dot (normalize dv) axis) > 0.98 and d < best do best = d
            )
            if best < 1e9 do len = best
            bones[i].length = len
        )
        if link do
            for i = 1 to nb where mdl.bones[i].parent >= 0 do bones[i].parent = bones[mdl.bones[i].parent + 1]
        -- bind (T) pose; parents come before their children in the file
        for i = 1 to nb do bones[i].transform = scaledMat mdl.bones[i].bind s
        bones
    )

    fn makeMesh mdl me mats s prefix =
    (
        local verts = for p in me.pos collect p * s
        local obj = mesh vertices:verts faces:me.geoFaces
        obj.name = prefix + me.name
        if me.uvs.count > 0 do
        (
            setNumTVerts obj me.uvs.count
            for i = 1 to me.uvs.count do setTVert obj i me.uvs[i]
            buildTVFaces obj
            for f = 1 to me.uvFaces.count do setTVFace obj f me.uvFaces[f]
        )
        if me.colors.count > 0 do
        (
            setNumCPVVerts obj me.colors.count
            for i = 1 to me.colors.count do setVertColor obj i me.colors[i]
            buildVCFaces obj
            for f = 1 to me.uvFaces.count do setVCFace obj f me.uvFaces[f]
        )
        for f = 1 to me.geoFaces.count do setFaceSmoothGroup obj f 1
        update obj
        if me.material >= 0 and me.material < mats.count do obj.material = mats[me.material + 1]
        obj
    )

    -- shows `modi` of `obj` in the modify panel (needed by skinOps and Edit Normals)
    fn showInModPanel obj modi =
    (
        clearSelection()
        select obj
        setCommandPanelTaskMode #modify
        modPanel.setCurrentObject modi ui:true
        if modPanel.getCurrentObject() != modi do
        (
            completeRedraw()
            try (windows.processPostedMessages()) catch ()
            setCommandPanelTaskMode #modify
            modPanel.setCurrentObject modi ui:true
        )
        modPanel.getCurrentObject() == modi
    )

    -- Game normals: explicit normals per face corner, set through an Edit Normals
    -- modifier that is collapsed into the mesh (Editable Mesh keeps explicit normals)
    fn applyNormals obj me =
    (
        if me.normals.count == 0 do return false
        local en = Edit_Normals()
        addModifier obj en
        if not (showInModPanel obj en) do throw ("could not show Edit Normals of " + obj.name + " in the modify panel")
        -- the modifier builds its normals once evaluated in the modify panel
        local n0 = 0
        for t = 1 to 20 while (n0 = en.GetNumNormals node:obj) == 0 do
        (
            enableSceneRedraw()
            completeRedraw()
            try (windows.processPostedMessages()) catch ()
            showInModPanel obj en
        )
        if n0 == 0 do throw ("Edit Normals on " + obj.name + " has no normals")
        -- one normal per face corner, then each corner gets its game normal
        if n0 > 0 do en.Break selection:#{1..n0} node:obj
        for f = 1 to me.uvFaces.count do
        (
            local c = me.uvFaces[f]
            local ids = #(c.x as integer, c.y as integer, c.z as integer)
            for k = 1 to 3 do
            (
                local id = en.GetNormalID f k node:obj
                en.SetNormal id me.normals[ids[k]] node:obj
            )
        )
        local n1 = en.GetNumNormals node:obj
        -- SetNormalExplicit takes one normal index (not a bit array)
        for i = 1 to n1 do en.SetNormalExplicit i explicit:true node:obj
        collapseStack obj
        true
    )

    fn skinMesh obj me bones =
    (
        -- bones this mesh uses, in first-use order
        local used = #()
        for w in me.weights do for id in w[1] do appendIfUnique used id
        if used.count == 0 do return undefined
        local sk = Skin()
        addModifier obj sk
        if not (showInModPanel obj sk) do throw ("could not show the Skin of " + obj.name + " in the modify panel")
        sk.bone_Limit = 4
        for i = 1 to used.count do skinOps.addBone sk bones[used[i]] (if i == used.count then 1 else 0)
        -- Skin builds its per-vertex data only once it has been evaluated in the modify panel;
        -- before that ReplaceVertexWeights fails with "Exceeded the vertex count"
        local tries = 0
        while (skinOps.GetNumberVertices sk) < me.weights.count and tries < 20 do
        (
            enableSceneRedraw()
            completeRedraw()
            try (windows.processPostedMessages()) catch ()
            showInModPanel obj sk
            tries += 1
        )
        if (skinOps.GetNumberVertices sk) < me.weights.count do
            throw ("Skin on " + obj.name + " has " + ((skinOps.GetNumberVertices sk) as string) + " vertices, expected " + (me.weights.count as string))
        -- skin bone ids are looked up by name (bone names are unique)
        local names = for k = 1 to (skinOps.GetNumberBones sk) collect (skinOps.GetBoneName sk k 0)
        local skinId = #()
        for id in used do skinId[id] = findItem names bones[id].name
        for v = 1 to me.weights.count do
        (
            local w = me.weights[v]
            local ids = for id in w[1] collect skinId[id]
            skinOps.ReplaceVertexWeights sk v ids w[2]
        )
        sk
    )

    -- keys every bone on every frame of one animation, starting at frame `start`
    fn keyAnimation mdl an bones s start =
    (
        local f = fopen mdl.path "rb"
        fseek f an.offset #seek_set
        local nb = mdl.bones.count
        with animate on
        (
            for fr = 0 to an.frames - 1 do
            (
                local mats = for i = 1 to nb collect readMat f
                at time (start + fr)
                (
                    for i = 1 to nb do bones[i].transform = scaledMat mats[i] s
                )
                progressUpdate (100.0 * fr / an.frames)
                if getProgressCancel() do (fclose f; throw "cancelled")
            )
        )
        fclose f
    )

    fn importModel mdl opts =
    (
        -- opts: #(scale, boneSize, skin, link, hidden, animIndex (0 none, -1 all), restPose, gameNormals, tposeFrame, wiredBones)
        local s = opts[1]
        local prefix = ""
        undo off
        (
            local mats = for mt in mdl.materials collect makeMaterial mdl mt
            local bones = #()
            local objs = #()
            progressStart ("Importing " + mdl.label)
            with redraw off
            (
                bones = makeBones mdl s opts[2] opts[4]
                setBoneStyle bones opts[10]
                for i = 1 to mdl.meshes.count do
                (
                    local me = mdl.meshes[i]
                    if (me.hidden and not opts[5]) or me.geoFaces.count == 0 do continue
                    local o = makeMesh mdl me mats s prefix
                    append objs #(o, me)
                    progressUpdate (100.0 * i / mdl.meshes.count)
                )
            )
            -- The modify panel (Edit Normals, Skin) does not work while a progress bar is
            -- up, so these steps report to the prompt line instead
            progressEnd()
            enableSceneRedraw()
            -- game normals before Skin (they are skinned with the mesh)
            if opts[8] do
                for i = 1 to objs.count do
                (
                    pushPrompt ("fsysview: game normals " + (i as string) + "/" + (objs.count as string) + "  " + objs[i][1].name)
                    applyNormals objs[i][1] objs[i][2]
                    popPrompt()
                )
            -- Skin needs the modify panel and the bones in the bind pose
            if opts[3] and bones.count > 0 then
            (
                for i = 1 to objs.count do
                (
                    pushPrompt ("fsysview: skin " + (i as string) + "/" + (objs.count as string) + "  " + objs[i][1].name)
                    skinMesh objs[i][1] objs[i][2] bones
                    popPrompt()
                )
            )
            else if bones.count > 0 do
            (
                -- no skin: link each mesh to its owner bone so it still follows the skeleton
                for o in objs where o[2].owner >= 0 do o[1].parent = bones[o[2].owner + 1]
            )
            clearSelection()
            for o in objs where o[2].hidden do o[1].isHidden = true  -- after skinning (hidden objects cannot be selected)
            -- pose / animation
            local ai = opts[6]
            if ai == 0 then
            (
                -- bones are already in the T-pose (the pose the meshes were modelled and skinned in)
                if opts[7] do for i = 1 to bones.count do bones[i].transform = scaledMat mdl.bones[i].rest s
            )
            else
            (
                local list = if ai == -1 then mdl.anims else #(mdl.anims[ai])
                if list.count > 0 do
                (
                    frameRate = amax 1 ((list[1].fps + 0.5) as integer)
                    local total = 0
                    for an in list do total += an.frames
                    -- optional T-pose key on frame 0; the animation then starts on frame 1
                    local start = if opts[9] then 1 else 0
                    animationRange = interval 0 (amax 1 (total - 1 + start))
                    if opts[9] do
                    (
                        with animate on (at time 0 (for i = 1 to bones.count do bones[i].transform = scaledMat mdl.bones[i].bind s))
                        try (FrameTagManager.CreateNewTag "T-pose" 0) catch ()
                    )
                    for an in list do
                    (
                        progressStart ("Animation " + an.name)
                        keyAnimation mdl an bones s start
                        progressEnd()
                        try (if ai == -1 do FrameTagManager.CreateNewTag an.name start) catch ()
                        start += an.frames
                    )
                    sliderTime = 0
                )
            )
            -- group the import under a root helper named after the model
            local root = Point name:(mdl.name + "_root") size:(opts[2] * 4) box:true cross:false
            for b in bones where b.parent == undefined do b.parent = root
            for o in objs where o[1].parent == undefined do o[1].parent = root
        )
        completeRedraw()
        format "fsysview import: % - % bones, % meshes, % materials\n" mdl.label bones.count objs.count mats.count
        #(mdl, bones, s)
    )

    -- Puts the imported skeleton in the T-pose (#tpose: the bind pose the meshes were
    -- modelled and skinned in) or the rest pose (#rest). Animated bones get a key on
    -- the current frame instead, so the animation is not shifted.
    fn setPose imp which =
    (
        local mdl = imp[1], bones = imp[2], s = imp[3]
        for b in bones where not isValidNode b do throw "the imported bones were deleted"
        local animated = false
        for b in bones while not animated do animated = b.isAnimated
        local mats = for i = 1 to bones.count collect scaledMat (if which == #tpose then mdl.bones[i].bind else mdl.bones[i].rest) s
        undo "fsysview pose" on
        (
            if animated then
                with animate on (at time sliderTime (for i = 1 to bones.count do bones[i].transform = mats[i]))
            else
                for i = 1 to bones.count do bones[i].transform = mats[i]
        )
        completeRedraw()
        animated
    )

    -- ------------------------------------------------------------------ UI
    rollout FsysViewImport "fsysview .fsys importer" width:330
    (
        local models = #()   -- #(fvmPath, label, summary)
        local loaded = undefined
        local lastImport = undefined

        group "fsysview.exe (the .fsys decoder)"
        (
            edittext edtExe "" width:270 across:2
            button btnExe "..." width:30 align:#right offset:[0, -2]
        )
        group "Archive"
        (
            button btnOpen "Open .fsys..." width:300
            label lblFile "" align:#left
            dropdownlist ddlModel "Model" width:300
            label lblSummary "" align:#left
        )
        group "Animation"
        (
            dropdownlist ddlAnim "" width:300
            radiobuttons rdoPose "Without animation:" labels:#("T-pose", "Rest pose") default:1 columns:2 align:#left
            checkbox chkTposeKey "Key a T-pose on frame 0 (animation from frame 1)" checked:false
        )
        group "Options"
        (
            spinner spnScale "Scale " range:[0.001, 1000, 1] type:#float fieldwidth:60 align:#left
            spinner spnBone "Bone size " range:[0.01, 100, 0.5] type:#float fieldwidth:60 align:#left
            checkbox chkNormals "Game normals (explicit, as in the game)" checked:true
            checkbox chkSkin "Skin modifier (weights)" checked:true
            checkbox chkLink "Link bones in a hierarchy" checked:true
            checkbox chkWire "Yellow wired bones (wireframe, not rendered)" checked:true
            checkbox chkHidden "Import hidden parts (hidden in the scene)" checked:true
        )
        button btnImport "Import" width:300 height:30 enabled:false
        group "Pose of the last import"
        (
            button btnTpose "T-pose" width:145 across:2 enabled:false
            button btnRest "Rest pose" width:145 enabled:false
            label lblPose "Animated bones get a key on the current frame" align:#left
            button btnWire "Yellow wired bones" width:145 across:2 enabled:false
            button btnShaded "Shaded bones" width:145 enabled:false
        )
        label lblNote "Converted files go to <archive>_fsysview next to the .fsys" align:#left

        fn loadModel i =
        (
            loaded = undefined
            ddlAnim.items = #()
            btnImport.enabled = false
            if i < 1 or i > models.count do return false
            loaded = readFvm models[i][1] models[i][2]
            lblSummary.text = models[i][3]
            ddlAnim.items = #("(none: bind / rest pose)", "(all, back to back with frame tags)") + (for a in loaded.anims collect (a.name + "  (" + (a.frames as string) + " frames)"))
            ddlAnim.selection = if loaded.anims.count > 0 then 3 else 1
            btnImport.enabled = true
            true
        )

        on FsysViewImport open do
        (
            local p = getINISetting iniFile "fsysview" "exe"
            if p == "" do p = scriptDir + "fsysview.exe"
            edtExe.text = p
            local w = getINISetting iniFile "fsysview" "wiredBones"
            if w != "" do chkWire.checked = (w == "1")
        )
        on chkWire changed v do setINISetting iniFile "fsysview" "wiredBones" (if v then "1" else "0")
        on btnExe pressed do
        (
            local p = getOpenFileName caption:"Locate fsysview.exe" types:"fsysview.exe|fsysview.exe|Programs (*.exe)|*.exe"
            if p != undefined do (edtExe.text = p; setINISetting iniFile "fsysview" "exe" p)
        )
        on edtExe entered t do setINISetting iniFile "fsysview" "exe" t
        on btnOpen pressed do
        (
            if not doesFileExist edtExe.text do (messageBox "Locate fsysview.exe first." title:"fsysview"; return false)
            local p = getOpenFileName caption:"Open a Pokemon .fsys archive" types:"FSYS archive (*.fsys)|*.fsys|All files (*.*)|*.*"
            if p == undefined do return false
            local folder = (getFilenamePath p) + (getFilenameFile p) + "_fsysview\\"
            try
            (
                models = convertFsys edtExe.text p folder
            )
            catch
            (
                -- the archive's folder may be read-only: use the temp folder instead
                folder = (getDir #temp) + "\\fsysview\\" + (getFilenameFile p) + "\\"
                try (models = convertFsys edtExe.text p folder)
                catch (messageBox (getCurrentException()) title:"fsysview"; return false)
            )
            lblFile.text = filenameFromPath p
            ddlModel.items = for m in models collect m[2]
            ddlModel.selection = 1
            try (loadModel 1) catch (messageBox (getCurrentException()) title:"fsysview")
        )
        on ddlModel selected i do
        (
            try (loadModel i) catch (messageBox (getCurrentException()) title:"fsysview")
        )
        on btnImport pressed do
        (
            if loaded == undefined do return false
            local sel = ddlAnim.selection
            local ai = if sel <= 1 then 0 else if sel == 2 then -1 else sel - 2
            local opts = #(spnScale.value, spnBone.value, chkSkin.checked, chkLink.checked, chkHidden.checked, ai, rdoPose.state == 2, chkNormals.checked, chkTposeKey.checked, chkWire.checked)
            try
            (
                lastImport = importModel loaded opts
                btnTpose.enabled = true
                btnRest.enabled = true
                btnWire.enabled = true
                btnShaded.enabled = true
            )
            catch
            (
                progressEnd()
                local e = getCurrentException()
                if e != "cancelled" and (findString e "cancelled") == undefined do messageBox e title:"fsysview import"
            )
        )
        fn poseButton which =
        (
            if lastImport == undefined do return false
            try
            (
                local keyed = setPose lastImport which
                lblPose.text = (if which == #tpose then "T-pose" else "Rest pose") + (if keyed then (" keyed on frame " + ((sliderTime.frame as integer) as string)) else " set")
            )
            catch (messageBox (getCurrentException()) title:"fsysview")
        )
        on btnTpose pressed do poseButton #tpose
        on btnRest pressed do poseButton #rest
        fn styleButton wired =
        (
            if lastImport == undefined do return false
            undo "fsysview bone style" on (setBoneStyle lastImport[2] wired)
            completeRedraw()
        )
        on btnWire pressed do styleButton true
        on btnShaded pressed do styleButton false
    )

    createDialog FsysViewImport
)
