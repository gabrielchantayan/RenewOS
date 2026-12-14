// Studio IDs follow gallery order. The native catalog keeps its original IDs on disk.
const themes=themeCatalog.map(({name,image,dark,night,light,day},id)=>({
  id,name,dark,night,light,day,image:image?.replace('/themes/','images/')??null,
  playerMode:'Dark',menuMode:'Dark',backdrop:image?'Scenery':'Solid',
  layout:image?'Poster':'Split',selection:image?'Fill':'Tint',dense:false
}));
