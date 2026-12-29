// Render the original vector mark directly at each macOS icon size.
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

let folder = URL(fileURLWithPath:CommandLine.arguments[1],isDirectory:true)
try FileManager.default.createDirectory(at:folder,withIntermediateDirectories:true)
let colorSpace=CGColorSpace(name:CGColorSpace.sRGB)!
func color(_ hex:UInt32, _ alpha:CGFloat=1) -> CGColor {
    CGColor(colorSpace:colorSpace, components:[
        CGFloat((hex>>16)&255)/255,CGFloat((hex>>8)&255)/255,CGFloat(hex&255)/255,alpha])!
}
func draw(_ s:Int, _ name:String) {
    let g = CGContext(data:nil,width:s,height:s,bitsPerComponent:8,bytesPerRow:s*4,
                      space:colorSpace,bitmapInfo:CGImageAlphaInfo.premultipliedLast.rawValue)!
    let scale=CGFloat(s)/1024
    g.scaleBy(x:scale,y:scale)
    func round(_ x:CGFloat,_ y:CGFloat,_ w:CGFloat,_ h:CGFloat,_ radius:CGFloat) -> CGPath {
        CGPath(roundedRect:CGRect(x:x,y:y,width:w,height:h),cornerWidth:radius,cornerHeight:radius,transform:nil)
    }
    func shade(_ path:CGPath,_ colors:[CGColor],_ start:CGPoint,_ end:CGPoint) {
        g.saveGState()
        g.addPath(path)
        g.clip()
        let fill=CGGradient(colorsSpace:colorSpace,colors:colors as CFArray,locations:nil)!
        g.drawLinearGradient(fill,start:start,end:end,options:[.drawsBeforeStartLocation,.drawsAfterEndLocation])
        g.restoreGState()
    }
    let plate=round(100,100,824,824,189)
    g.saveGState()
    g.setShadow(offset:CGSize(width:0,height:-11*scale),blur:24*scale,color:color(0x160913,0.3))
    g.setFillColor(color(0x231c2b));g.addPath(plate);g.fillPath()
    g.restoreGState()
    shade(plate,[color(0x302638),color(0x15121a),color(0x100e15)],CGPoint(x:240,y:921),CGPoint(x:800,y:127))
    g.setLineWidth(4)
    g.setStrokeColor(color(0xFFFFFF,0.13));g.addPath(plate);g.strokePath()
    // Three staggered timeline clips. The inner mark follows the playhead.
    let lines:[(CGFloat,CGFloat,CGFloat,UInt32,UInt32)] = [
        (240,578,436,0xff8062,0xff394e),
        (297,461,480,0xff5853,0xff174e),
        (240,344,436,0xff355c,0xb90948)
    ]
    for (x,y,w,c1,c2) in lines {
        let h:CGFloat=102
        let path=round(x,y,w,h,44)
        shade(path,[color(c1),color(c2)],CGPoint(x:x,y:y+h),CGPoint(x:x+w,y:y))
    }
    let triangle=CGMutablePath()
    triangle.move(to:CGPoint(x:447,y:628))
    triangle.addQuadCurve(to:CGPoint(x:487,y:650),control:CGPoint(x:447,y:672))
    triangle.addLine(to:CGPoint(x:675,y:535))
    triangle.addQuadCurve(to:CGPoint(x:675,y:489),control:CGPoint(x:713,y:512))
    triangle.addLine(to:CGPoint(x:487,y:374))
    triangle.addQuadCurve(to:CGPoint(x:447,y:396),control:CGPoint(x:447,y:352))
    triangle.closeSubpath()
    g.saveGState()
    g.setShadow(offset:CGSize(width:0,height:-8*scale),blur:20*scale,color:color(0x54001b,0.4))
    g.setFillColor(color(0xfff6f3));g.addPath(triangle);g.fillPath()
    g.restoreGState()
    let target=folder.appendingPathComponent(name)
    let out=CGImageDestinationCreateWithURL(target as CFURL,UTType.png.identifier as CFString,1,nil)!
    CGImageDestinationAddImage(out,g.makeImage()!,nil)
    precondition(CGImageDestinationFinalize(out))
}
for size in [16,32,128,256,512] {
    let base="icon_\(size)x\(size)"
    draw(size,base+".png")
    draw(size*2,base+"@2x.png")
}
